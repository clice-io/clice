module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.selection;
import :semantic.semantics;
import :support.text;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// A name the focus file writes for a declaration, outside instantiations:
/// the reference, the scope it is written in, the node writing it and the
/// offset of its token; a name a macro expansion writes has none.
struct WrittenName {
    Reference reference;
    const clang::DeclContext* scope;
    const SemanticNode* node;
    std::optional<std::uint32_t> offset;
};

/// The scope the node at `index` is written in: its innermost enclosing
/// declaration that is a context, else the translation unit.
const clang::DeclContext* scope_of(CompilationUnit& unit,
                                   llvm::ArrayRef<Semantics::Node> entries,
                                   std::uint32_t index) {
    for(auto at = entries[index].parent; at != Semantics::invalid; at = entries[at].parent) {
        if(const auto* decl = entries[at].node.get<clang::Decl>()) {
            if(const auto* scope = llvm::dyn_cast<clang::DeclContext>(decl)) {
                return scope;
            }
        }
    }
    return unit.context().getTranslationUnitDecl();
}

/// Every name the focus file writes past `after`.
std::vector<WrittenName> written_names(CompilationUnit& unit, std::uint32_t after) {
    auto focus = unit.focus_file();
    auto entries = unit.get<Semantics>().node_entries();
    std::vector<WrittenName> names;
    for(std::uint32_t i = 0; i < entries.size(); i += 1) {
        const auto& entry = entries[i];
        if(!entry.node.is_ast()) {
            break;
        }
        if(entry.flags.in_instantiation) {
            continue;
        }
        for(auto& reference: resolve_references(entry.node)) {
            if(reference.location.isInvalid() || reference.later_piece) {
                continue;
            }
            std::optional<std::uint32_t> offset;
            if(reference.location.isFileID()) {
                offset = focus.offset(reference.location);
                if(!offset) {
                    continue;
                }
            } else if(auto seen = focus.offset(reference.location); !seen || *seen < after) {
                continue;
            }
            if(offset && *offset < after) {
                continue;
            }
            names.push_back({reference, scope_of(unit, entries, i), &entry.node, offset});
        }
    }
    return names;
}

/// The written qualifier right before the name token at `offset`: the
/// namespaces and the `::` after each, a leading `::` included. Nullopt
/// for none, or one naming a template's specialization (`vector<T>::`).
std::optional<LocalSourceRange> written_qualifier(CompilationUnit& unit, std::uint32_t offset) {
    auto focus = unit.focus_file();
    const auto& lexical = focus.lexical();
    llvm::ArrayRef<Token> tokens = lexical.tokens;
    auto kind = [&](std::optional<std::size_t> index) {
        return index ? focus.kind(tokens[*index]) : clang::tok::unknown;
    };
    std::size_t first = lexical.token_at(offset);
    if(first == tokens.size() || tokens[first].range.begin != offset) {
        return std::nullopt;
    }
    auto begin = first;
    while(kind(code_before(tokens, begin)) == clang::tok::coloncolon) {
        auto colons = *code_before(tokens, begin);
        auto component = code_before(tokens, colons);
        if(kind(component) == clang::tok::identifier) {
            begin = *component;
        } else if(kind(component) == clang::tok::greater) {
            return std::nullopt;
        } else {
            begin = colons;
            break;
        }
    }
    if(begin == first) {
        return std::nullopt;
    }
    return LocalSourceRange{tokens[begin].range.begin, offset};
}

/// Whether `decl` is a member of `ns`, through its inline namespaces.
bool declared_in(const clang::Decl* decl, const clang::NamespaceDecl* ns) {
    const auto* scope = decl->getDeclContext();
    while(scope->isInlineNamespace() || scope->isTransparentContext()) {
        if(scope->Equals(ns)) {
            return true;
        }
        scope = scope->getParent();
    }
    return scope->Equals(ns);
}

/// The namespaces whose members argument-dependent lookup finds for an
/// argument of `type`: those of the class or enumeration it names, through
/// pointers, references and arrays.
const clang::DeclContext* associated_namespace(clang::QualType type) {
    while(true) {
        type = type.getNonReferenceType();
        if(const auto* pointer = type->getAs<clang::PointerType>()) {
            type = pointer->getPointeeType();
        } else if(const auto* array = type->getAsArrayTypeUnsafe()) {
            type = array->getElementType();
        } else {
            break;
        }
    }
    const auto* tag = type->getAsTagDecl();
    return tag ? tag->getDeclContext()->getEnclosingNamespaceContext() : nullptr;
}

/// Whether argument-dependent lookup may find a function for a call
/// passing `arguments`: one of them has a class or enumeration type.
bool argument_dependent(llvm::ArrayRef<const clang::Expr*> arguments) {
    return ranges::any_of(arguments, [](const clang::Expr* argument) {
        return argument->isTypeDependent() || associated_namespace(argument->getType());
    });
}

/// The arguments of the call `node` names its callee for; empty for no call.
llvm::SmallVector<const clang::Expr*, 4> call_arguments(CompilationUnit& unit,
                                                        const SemanticNode& node) {
    const auto* expr = node.get<clang::Expr>();
    if(!expr) {
        return {};
    }
    // The callee's node is a child of the call, which the tree around the
    // name finds.
    auto range = editable_range(unit, expr->getSourceRange());
    if(!range) {
        return {};
    }
    auto tree = SelectionTree::create_right(unit, *range);
    for(const auto* current = tree.common_ancestor(); current; current = current->parent) {
        const auto* call = current->get<clang::CallExpr>();
        if(call && call->getCallee()->IgnoreImplicit() == expr) {
            return {call->arg_begin(), call->arg_end()};
        }
        if(!current->get<clang::Expr>()) {
            break;
        }
    }
    return {};
}

/// Where a using-declaration bringing a name into the file scope holding
/// the use at `offset` goes: after the last using-declaration there
/// before the use, else before the declaration holding the use; none in
/// a header's global scope, where it would reach every includer.
std::optional<TextReplacement> using_insertion(const Context* ctx,
                                               CompilationUnit& unit,
                                               std::uint32_t offset,
                                               llvm::StringRef line) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto* top = file_scope_decl_at(unit, offset);
    auto lines = top ? declaration_lines(unit, top) : std::nullopt;
    if(!lines || lines->file != focus.file()) {
        return std::nullopt;
    }
    const auto* scope = top->getLexicalDeclContext();
    while(!scope->isFileContext()) {
        scope = scope->getLexicalParent();
    }
    if(scope->isTranslationUnit() && ctx && ctx->focus_is_header) {
        return std::nullopt;
    }
    std::optional<std::uint32_t> after;
    for(const auto* decl: scope->decls()) {
        if(!llvm::isa<clang::UsingDecl>(decl)) {
            continue;
        }
        auto range = editable_range(unit, decl->getSourceRange());
        if(range && range->end <= lines->range.begin) {
            after = line_end(content, range->end);
        }
    }
    if(after) {
        auto indent = line_indent(content, *after - 1);
        return TextReplacement{
            {*after, *after},
            std::format("{}{}\n", indent, line)
        };
    }
    auto at = lines->range.begin;
    return TextReplacement{
        {at, at},
        std::format("{}{}\n\n", line_indent(content, at), line)
    };
}

/// The written name of the namespace a using-directive nominates, its
/// qualifier included (`std`, `::a::b`), and where the directive's text
/// ends, past its `;`.
struct Directive {
    std::string spelled;
    LocalSourceRange range;
};

std::optional<Directive> directive_text(CompilationUnit& unit,
                                        const clang::UsingDirectiveDecl* directive) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto begin = directive->getQualifierLoc() ? directive->getQualifierLoc().getBeginLoc()
                                              : directive->getIdentLocation();
    auto name = editable_range(unit, {begin, directive->getIdentLocation()});
    auto whole = editable_range(unit, directive->getSourceRange());
    if(!name || !whole) {
        return std::nullopt;
    }
    const auto& lexical = focus.lexical();
    auto last = lexical.token_at(whole->end - 1);
    auto semi = code_after(lexical.tokens, last);
    if(!semi || focus.kind(lexical.tokens[*semi]) != clang::tok::semi) {
        return std::nullopt;
    }
    return Directive{
        .spelled = content.slice(name->begin, name->end).str(),
        .range = {whole->begin, lexical.tokens[*semi].range.end},
    };
}

}  // namespace

void using_directive(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto content = unit.focus_file().content();
    const auto* directive = ctx.node.get<clang::UsingDirectiveDecl>();
    const auto* ns = directive->getNominatedNamespace();
    // What another directive in the namespace nominates, the uses do not
    // tell apart from its own members.
    if(!ns || !ns->using_directives().empty()) {
        return;
    }
    auto text = directive_text(unit, directive);
    if(!text) {
        return;
    }
    // A directive in a block applies to the rest of the block; one in a
    // namespace wherever that namespace's scope continues.
    const auto* scope = directive->getDeclContext();
    std::optional<std::uint32_t> block_end;
    if(scope->isFunctionOrMethod()) {
        for(const auto* node = &ctx.node; node; node = node->parent) {
            if(const auto* block = node->get<clang::CompoundStmt>()) {
                auto range = editable_range(unit, block->getSourceRange());
                if(!range) {
                    return;
                }
                block_end = range->end;
                break;
            }
        }
    }
    auto in_scope = [&](const WrittenName& name) {
        if(block_end) {
            return name.offset && *name.offset < *block_end;
        }
        return scope->Encloses(name.scope) || scope->Equals(name.scope);
    };

    // The names the directive brings that the file writes unqualified, and
    // the places to qualify. One a macro expansion writes, a dependent
    // call's candidate, a literal operator's or an operator only the
    // directive finds keeps the directive from being removed.
    llvm::StringMap<bool> brought;
    std::vector<std::uint32_t> qualified;
    bool removable = true;
    for(auto& name: written_names(unit, text->range.end)) {
        const auto* decl = name.reference.decl;
        if(!in_scope(name) || name.reference.kind.declares() || !declared_in(decl, ns) ||
           (name.offset && written_qualifier(unit, *name.offset))) {
            continue;
        }
        if(name.offset) {
            auto previous = code_before(unit.focus_file().lexical().tokens,
                                        unit.focus_file().lexical().token_at(*name.offset));
            auto kind = previous ? unit.focus_file().kind(
                                       unit.focus_file().lexical().tokens[*previous])
                                 : clang::tok::unknown;
            if(kind == clang::tok::coloncolon || kind == clang::tok::period ||
               kind == clang::tok::arrow) {
                continue;
            }
        }
        auto declared = decl->getDeclName();
        switch(declared.getNameKind()) {
            case clang::DeclarationName::CXXOperatorName: {
                // A call through the operator's symbol finds it by the
                // arguments' namespaces, or by the directive alone.
                const auto* call = name.node->get<clang::CXXOperatorCallExpr>();
                bool associated = call && ranges::any_of(call->arguments(), [&](const auto* arg) {
                    const auto* found = associated_namespace(arg->getType());
                    return found && found->Equals(decl->getDeclContext()->getEnclosingNamespaceContext());
                });
                if(!associated) {
                    brought[declared.getAsString()] = false;
                    removable = false;
                }
                continue;
            }
            case clang::DeclarationName::CXXLiteralOperatorName:
                brought[declared.getAsString()] = false;
                removable = false;
                continue;
            case clang::DeclarationName::Identifier: break;
            default: continue;
        }
        brought[declared.getAsString()] |= llvm::isa<clang::NamespaceDecl>(decl);
        if(!name.offset || name.reference.kind.is_one_of(RelationKind::Candidate,
                                                         RelationKind::Guess)) {
            removable = false;
            continue;
        }
        qualified.push_back(*name.offset);
    }

    auto removed = removed_text(content, text->range);
    if(!brought.empty()) {
        auto indent = line_indent(content, text->range.begin);
        std::vector<std::string> lines;
        for(auto& entry: brought) {
            lines.push_back(
                entry.second
                    ? std::format("namespace {0} = {1}::{0};", entry.getKey(), text->spelled)
                    : std::format("using {}::{};", text->spelled, entry.getKey()));
        }
        ranges::sort(lines);
        out.push_back(CodeAction{
            .title = std::format("Replace 'using namespace {}' with using-declarations",
                                 text->spelled),
            .kind = action_kind::using_declarations,
            .edits = {{text->range, llvm::join(lines, "\n" + indent.str())}},
        });
    }
    if(!removable) {
        return;
    }
    std::vector<TextReplacement> edits{
        {removed, ""}
    };
    ranges::sort(qualified);
    qualified.erase(ranges::unique(qualified).begin(), qualified.end());
    for(auto offset: qualified) {
        edits.push_back({
            {offset, offset},
            text->spelled + "::"
        });
    }
    out.push_back(CodeAction{
        .title = std::format("Remove 'using namespace {}' and qualify the names it brings",
                             text->spelled),
        .kind = action_kind::remove_using_namespace,
        .edits = std::move(edits),
    });
}

void add_using(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto content = unit.focus_file().content();
    // The name the node writes with its qualifier, not a name inside its
    // template arguments.
    const clang::NamedDecl* decl = nullptr;
    clang::SourceLocation location;
    llvm::SmallVector<const clang::Expr*, 4> arguments;
    if(const auto* expr = ctx.node.get<clang::DeclRefExpr>()) {
        if(!expr->hasQualifier()) {
            return;
        }
        decl = expr->getFoundDecl();
        location = expr->getLocation();
        arguments = call_arguments(unit, SemanticNode(static_cast<const clang::Stmt*>(expr)));
    } else if(const auto* type = ctx.node.get<clang::TypeLoc>()) {
        for(auto& reference: resolve_references(SemanticNode(*type))) {
            if(reference.location.isValid() && !reference.kind.declares()) {
                decl = reference.decl;
                location = reference.location;
                break;
            }
        }
    }
    if(!decl || !location.isFileID() || !decl->getIdentifier() ||
       !decl->getDeclContext()->getRedeclContext()->isNamespace()) {
        return;
    }
    auto offset = unit.focus_file().offset(location);
    auto qualifier = offset ? written_qualifier(unit, *offset) : std::nullopt;
    if(!qualifier) {
        return;
    }
    // The use must find the declaration unqualified: the using-declaration
    // brings it, unless a closer one hides it; a function call may find
    // more by its arguments' namespaces.
    const auto* scope = &ctx.node.decl_context();
    auto found = unqualified_lookup(scope, decl->getDeclName());
    if(!found.empty() && found != decltype(found){entity_of(decl)}) {
        return;
    }
    if(decl->getAsFunction() && argument_dependent(arguments)) {
        return;
    }
    auto spelled = content.slice(qualifier->begin, qualifier->end);
    std::vector<TextReplacement> edits;
    if(found.empty()) {
        auto insertion = using_insertion(&ctx,
                                         unit,
                                         qualifier->begin,
                                         std::format("using {}{};", spelled, decl->getName()));
        if(!insertion) {
            return;
        }
        edits.push_back(std::move(*insertion));
    }
    edits.push_back({*qualifier, ""});
    out.push_back(CodeAction{
        .title = std::format("Add a using-declaration for '{}{}'", spelled, decl->getName()),
        .kind = action_kind::add_using,
        .edits = std::move(edits),
    });
}

void drop_qualifiers(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    auto content = unit.focus_file().content();
    const auto* introducer = ctx.node.get<clang::NamedDecl>();
    auto end = editable_range(unit, introducer->getSourceRange());
    if(!end) {
        return;
    }
    const auto* scope = introducer->getDeclContext();
    auto in_scope = [&](const clang::DeclContext* at) {
        return scope->Equals(at) || scope->Encloses(at);
    };
    std::vector<TextReplacement> edits;

    // `using ns::Foo;` makes `ns::` redundant where `Foo` finds it.
    if(const auto* declaration = llvm::dyn_cast<clang::UsingDecl>(introducer)) {
        llvm::SmallVector<const clang::Decl*, 2> targets;
        for(const auto* shadow: declaration->shadows()) {
            targets.push_back(entity_of(shadow->getTargetDecl()));
        }
        ranges::sort(targets);
        targets.erase(ranges::unique(targets).begin(), targets.end());
        if(targets.empty() || !declaration->getQualifier()) {
            return;
        }
        for(auto& name: written_names(unit, end->end)) {
            const auto* decl = name.reference.decl;
            if(!name.offset || name.reference.kind.declares() || !in_scope(name.scope) ||
               !ranges::contains(targets, entity_of(decl))) {
                continue;
            }
            auto qualifier = written_qualifier(unit, *name.offset);
            if(!qualifier || unqualified_lookup(name.scope, decl->getDeclName()) != targets ||
               (decl->getAsFunction() && argument_dependent(call_arguments(unit, *name.node)))) {
                continue;
            }
            edits.push_back({*qualifier, ""});
        }
        if(edits.empty()) {
            return;
        }
        out.push_back(CodeAction{
            .title = std::format("Drop the qualifiers 'using {}' makes redundant",
                                 content.slice(editable_range(unit, declaration->getQualifierLoc()
                                                                         .getBeginLoc())
                                                   ->begin,
                                               end->end)),
            .kind = action_kind::drop_qualifiers,
            .edits = std::move(edits),
        });
        return;
    }

    // `using Y = ns::Foo;` stands for what `ns::Foo` spells, wherever `Y`
    // finds the alias.
    const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(introducer);
    auto written = alias->getTypeSourceInfo()->getTypeLoc();
    auto target = editable_range(unit, written.getSourceRange());
    if(!target || alias->getName().empty()) {
        return;
    }
    auto compact = [](llvm::StringRef text) {
        std::string result;
        for(char c: text) {
            if(!clang::isWhitespace(c)) {
                result += c;
            }
        }
        return result;
    };
    auto spelled = compact(content.slice(target->begin, target->end));
    auto canonical = context.getCanonicalType(alias->getUnderlyingType());
    auto entries = unit.get<Semantics>().node_entries();
    for(std::uint32_t i = 0; i < entries.size();) {
        const auto& entry = entries[i];
        if(!entry.node.is_ast()) {
            break;
        }
        const auto* type = entry.node.get<clang::TypeLoc>();
        auto range = type ? editable_range(unit, type->getSourceRange()) : std::nullopt;
        if(!range || entry.flags.in_instantiation || range->begin < end->end ||
           compact(content.slice(range->begin, range->end)) != spelled ||
           context.getCanonicalType(type->getType()) != canonical) {
            i += 1;
            continue;
        }
        const auto* at = scope_of(unit, entries, i);
        auto found = unqualified_lookup(at, alias->getDeclName());
        if(in_scope(at) && found == decltype(found){entity_of(alias)}) {
            edits.push_back({*range, alias->getName().str()});
        }
        i = entry.subtree_end;
    }
    if(edits.empty()) {
        return;
    }
    out.push_back(CodeAction{
        .title = std::format("Replace '{}' with '{}'",
                             content.slice(target->begin, target->end),
                             alias->getName()),
        .kind = action_kind::drop_qualifiers,
        .edits = std::move(edits),
    });
}

void using_for_correction(CompilationUnit& unit,
                          LocalSourceRange selection,
                          std::vector<CodeAction>& out) {
    namespace diag = clang::diag;
    auto focus = unit.focus_file();
    auto content = focus.content();
    for(const auto& diagnostic: unit.diagnostics()) {
        switch(diagnostic.id.value) {
            case diag::err_undeclared_var_use_suggest:
            case diag::err_unknown_typename_suggest:
            case diag::err_unknown_type_or_class_name_suggest:
            case diag::err_no_template_suggest: break;
            default: continue;
        }
        if(!focus.contains(diagnostic.fid) || !diagnostic.range.intersects(selection) ||
           diagnostic.fix.size() != 1) {
            continue;
        }
        // The fix writes the same name, qualified: `Foo` to `ns::Foo`.
        const auto& fix = diagnostic.fix.front();
        auto name = content.slice(fix.range.begin, fix.range.end);
        llvm::StringRef corrected = fix.text;
        if(name.empty() || !corrected.consume_back(name) || !corrected.ends_with("::")) {
            continue;
        }
        // The compiler went on with the corrected name: what it found there
        // is a namespace's member a using-declaration may name.
        auto tree = SelectionTree::create_right(unit, fix.range);
        const auto* node = tree.common_ancestor();
        if(!node) {
            continue;
        }
        llvm::SmallVector<Reference, 2> references;
        if(const auto* stmt = node->get<clang::Stmt>()) {
            references = resolve_references(SemanticNode(stmt));
        } else if(const auto* type = node->get<clang::TypeLoc>()) {
            references = resolve_references(SemanticNode(*type));
        }
        const clang::NamedDecl* decl = nullptr;
        for(auto& reference: references) {
            if(!reference.kind.declares()) {
                decl = reference.decl;
            }
        }
        if(!decl || !decl->getDeclContext()->getRedeclContext()->isNamespace() ||
           !unqualified_lookup(&node->decl_context(), decl->getDeclName()).empty()) {
            continue;
        }
        auto line = std::format("using {}{};", corrected, name);
        auto insertion = using_insertion(nullptr, unit, fix.range.begin, line);
        if(!insertion) {
            continue;
        }
        out.push_back(CodeAction{
            .title = std::format("Add '{}'", line),
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = {std::move(*insertion)},
        });
    }
}

}  // namespace clice::feature::action
