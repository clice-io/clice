module clice;

import :compile.compilation;
import :compile.inactive_regions;
import :feature.code_actions.action;
import :semantic.selection;
import :semantic.semantics;
import :support.text;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// A name the focus file writes for a declaration, outside instantiations:
/// the reference, the scope it is written in, the node writing it, the
/// offset of its token, which a name a macro expansion writes has none of,
/// and where the file shows it: the token, or the macro's expansion.
struct WrittenName {
    Reference reference;
    const clang::DeclContext* scope;
    const SemanticNode* node;
    std::optional<std::uint32_t> offset;
    std::uint32_t seen;
};

/// The scope a name at `offset` the node at `index` writes is looked up
/// in: its innermost enclosing declaration that is a context, else the
/// translation unit.
const clang::DeclContext* scope_of(CompilationUnit& unit,
                                   llvm::ArrayRef<Semantics::Node> entries,
                                   std::uint32_t index,
                                   std::uint32_t offset) {
    for(auto at = entries[index].parent; at != Semantics::invalid; at = entries[at].parent) {
        const auto* decl = entries[at].node.get<clang::Decl>();
        const auto* scope = llvm::dyn_cast_if_present<clang::DeclContext>(decl);
        if(!scope) {
            continue;
        }
        // A return type written before the function's name is looked up
        // where the function is declared (`ns::Foo S::make()` outside `S`).
        if(const auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
            auto name = unit.focus_file().offset(function->getLocation());
            if(name && offset < *name) {
                return function->getLexicalDeclContext();
            }
        }
        return scope;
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
            auto seen = focus.offset(reference.location);
            if(!seen || *seen < after) {
                continue;
            }
            auto offset = reference.location.isFileID() ? seen : std::nullopt;
            names.push_back(
                {reference, scope_of(unit, entries, i, *seen), &entry.node, offset, *seen});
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

/// Whether `decl` is a member of `ns`, through its inline namespaces, or a
/// using-declaration there brings it (`namespace api { using
/// detail::Widget; }`).
bool declared_in(const clang::NamedDecl* decl, const clang::NamespaceDecl* ns) {
    const auto* scope = decl->getDeclContext();
    while(scope->isInlineNamespace() || scope->isTransparentContext()) {
        if(scope->Equals(ns)) {
            return true;
        }
        scope = scope->getParent();
    }
    if(scope->Equals(ns)) {
        return true;
    }
    return ranges::any_of(ns->lookup(decl->getDeclName()), [&](const clang::NamedDecl* found) {
        const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(found);
        return shadow && entity_of(shadow->getTargetDecl()) == entity_of(decl);
    });
}

/// The type the pointers, references and arrays of `type` lead to.
clang::QualType pointed_to(clang::QualType type) {
    while(true) {
        type = type.getNonReferenceType();
        if(const auto* pointer = type->getAs<clang::PointerType>()) {
            type = pointer->getPointeeType();
        } else if(const auto* array = type->getAsArrayTypeUnsafe()) {
            type = array->getElementType();
        } else {
            return type;
        }
    }
}

/// The namespace whose members argument-dependent lookup finds for an
/// argument of `type`: that of the class or enumeration it names, through
/// pointers, references and arrays.
const clang::DeclContext* associated_namespace(clang::QualType type) {
    const auto* tag = pointed_to(type)->getAsTagDecl();
    return tag ? tag->getDeclContext()->getEnclosingNamespaceContext() : nullptr;
}

/// The type an argument is written with, before the conversions to the
/// parameter: what argument-dependent lookup looks at.
clang::QualType written_type(const clang::Expr* argument) {
    return argument->IgnoreUnlessSpelledInSource()->getType();
}

/// Whether argument-dependent lookup may find a function for a call
/// passing `arguments`: one of them has a type of no fundamental type
/// alone — a class, an enumeration, a function whose parameters or result
/// are one, an overload set.
bool argument_dependent(llvm::ArrayRef<const clang::Expr*> arguments) {
    return ranges::any_of(arguments, [](const clang::Expr* argument) {
        if(argument->isTypeDependent()) {
            return true;
        }
        const auto* builtin = pointed_to(written_type(argument))->getAs<clang::BuiltinType>();
        return !builtin || builtin->isPlaceholderType();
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

/// Where `using <qualifier><name>;` for `target`, written so at the use
/// at `offset` in `from`, goes to bring it into the file scope holding the
/// use: after the last using-declaration there before the use, else before
/// the declaration holding the use; wherever it goes, the target and the
/// qualifier's first name are declared already, the same name as at the
/// use. None in a header's global scope, where it would reach every
/// includer.
std::optional<TextReplacement> using_insertion(CompilationUnit& unit,
                                               bool focus_is_header,
                                               std::uint32_t offset,
                                               const clang::DeclContext* from,
                                               const clang::NamedDecl* target,
                                               llvm::StringRef qualifier) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto& lexical = focus.lexical();
    const auto* top = file_scope_decl_at(unit, offset);
    auto lines = top ? declaration_lines(unit, top) : std::nullopt;
    if(!lines || lines->file != focus.file()) {
        return std::nullopt;
    }
    const auto* scope = top->getLexicalDeclContext();
    while(!scope->isFileContext()) {
        scope = scope->getLexicalParent();
    }
    if(scope->isTranslationUnit() && focus_is_header) {
        return std::nullopt;
    }
    llvm::SmallVector<const clang::Decl*, 2> first;
    if(!qualifier.starts_with("::")) {
        auto* name =
            &unit.context().Idents.get(qualifier.take_until([](char c) { return c == ':'; }));
        first = unqualified_lookup(from, name);
        if(first.empty() || unqualified_lookup(scope, name) != first) {
            return std::nullopt;
        }
    }
    auto declared_at = [&](std::uint32_t at) {
        auto location = unit.create_location(focus.file(), at);
        return unit.before(target->getCanonicalDecl()->getLocation(), location) &&
               ranges::all_of(first, [&](const clang::Decl* decl) {
                   return unit.before(decl->getLocation(), location);
               });
    };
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
    // One under another conditional directive than the use is no place.
    if(after &&
       (!declared_at(*after) || splits_conditional(lexical, {*after, lines->range.begin}))) {
        after.reset();
    }
    auto line = std::format("using {}{};", qualifier, target->getDeclName().getAsString());
    if(after) {
        auto indent = line_indent(content, *after - 1);
        return TextReplacement{
            {*after, *after},
            std::format("{}{}\n", indent, line)
        };
    }
    auto at = lines->range.begin;
    if(!declared_at(at)) {
        return std::nullopt;
    }
    return TextReplacement{
        {at, at},
        std::format("{}{}\n\n", line_indent(content, at), line)
    };
}

/// The edits once each: the declarators of one statement each write its
/// type (`ns::Foo a, b;`).
void drop_repeated(std::vector<TextReplacement>& edits) {
    auto key = [](const TextReplacement& edit) {
        return std::pair(edit.range.begin, edit.range.end);
    };
    ranges::sort(edits, {}, key);
    edits.erase(ranges::unique(edits, {}, key).begin(), edits.end());
}

/// The written name of the namespace a using-directive nominates, its
/// qualifier included (`std`, `::a::b`), and where the directive's text
/// ends, past its `;`.
struct DirectiveText {
    std::string spelled;
    LocalSourceRange range;
};

std::optional<DirectiveText> directive_text(CompilationUnit& unit,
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
    return DirectiveText{
        .spelled = content.slice(name->begin, name->end).str(),
        .range = {whole->begin, lexical.tokens[*semi].range.end},
    };
}

/// Where a declaration of `scope` the node `node` writes reaches past
/// itself: the rest of the block holding it, in a function; else wherever
/// that scope continues.
struct DeclarationScope {
    const clang::DeclContext* scope;

    /// The end of the block or the statement whose scope holds it, for a
    /// declaration in a function (`for(using T = int; ...)`).
    std::optional<std::uint32_t> block_end;

    bool covers(const clang::DeclContext* at, std::uint32_t offset) const {
        if(block_end) {
            return offset < *block_end;
        }
        return scope->Equals(at) || scope->Encloses(at);
    }
};

std::optional<DeclarationScope> reach_of(CompilationUnit& unit,
                                         const SelectionTree::Node& node,
                                         const clang::DeclContext* scope) {
    if(!scope->isFunctionOrMethod()) {
        return DeclarationScope{scope};
    }
    for(const auto* current = &node; current; current = current->parent) {
        const auto* block = current->get<clang::Stmt>();
        if(llvm::isa_and_present<clang::CompoundStmt,
                                 clang::ForStmt,
                                 clang::CXXForRangeStmt,
                                 clang::IfStmt,
                                 clang::SwitchStmt,
                                 clang::WhileStmt>(block)) {
            auto range = editable_range(unit, block->getSourceRange());
            if(!range) {
                return std::nullopt;
            }
            return DeclarationScope{scope, range->end};
        }
    }
    return std::nullopt;
}

}  // namespace

void using_directive(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto content = unit.focus_file().content();
    const auto* directive = ctx.node.get<clang::UsingDirectiveDecl>();
    const auto* ns = directive->getNominatedNamespace();
    // What another directive in the namespace nominates, the uses do not
    // tell apart from its own members.
    if(!ns->using_directives().empty()) {
        return;
    }
    auto text = directive_text(unit, directive);
    if(!text) {
        return;
    }
    // A directive at a header's namespace scope serves its includers too,
    // and one reaching code the preprocessor skipped serves that code: no
    // scan of this file's names sees those uses.
    auto reach = reach_of(unit, ctx.node, directive->getDeclContext());
    if(!reach || (ctx.focus_is_header && !reach->block_end)) {
        return;
    }
    auto skipped = inactive_regions(unit).regions;
    for(std::size_t i = 0; i + 1 < skipped.size(); i += 2) {
        if(skipped[i] >= text->range.end && (!reach->block_end || skipped[i] < *reach->block_end)) {
            return;
        }
    }
    // The nominated namespace as a qualifier spells it, without the global
    // scope's `::`.
    auto nominated = llvm::StringRef(text->spelled).ltrim(':');

    // The names the directive brings that the file writes unqualified, and
    // the places to qualify. One a macro expansion writes, a dependent
    // call's candidate, a literal operator's or an operator only the
    // directive finds keeps the directive from being removed; so does a
    // name qualified by the directive's own scope (`B::x`, `::x`), which
    // qualified lookup finds through the directive.
    llvm::StringMap<bool> brought;
    llvm::StringSet<> functions;
    std::vector<std::uint32_t> qualified;
    bool removable = true;
    auto focus = unit.focus_file();
    const auto& lexical = focus.lexical();
    auto& context = unit.context();
    const auto* scope = directive->getDeclContext();
    // The first name of the qualifier, `std` of `std::chrono`, must name
    // what it names at the directive at each use too.
    llvm::SmallVector<const clang::Decl*, 2> first;
    clang::IdentifierInfo* first_name = nullptr;
    if(!llvm::StringRef(text->spelled).starts_with("::")) {
        const clang::NamedDecl* written = directive->getNominatedNamespaceAsWritten();
        for(auto qualifier = directive->getQualifier();
            qualifier.getKind() == clang::NestedNameSpecifier::Kind::Namespace;) {
            auto [prefix_namespace, prefix] = qualifier.getAsNamespaceAndPrefix();
            written = prefix_namespace;
            qualifier = prefix;
        }
        first_name = written->getIdentifier();
        first.push_back(entity_of(written));
    }
    for(auto& name: written_names(unit, text->range.end)) {
        const auto* decl = name.reference.decl;
        if(name.reference.kind.declares() || !declared_in(decl, ns)) {
            continue;
        }
        if(name.offset) {
            auto kind_at = [&](std::optional<std::size_t> index) {
                return index ? focus.kind(lexical.tokens[*index]) : clang::tok::unknown;
            };
            auto previous = code_before(lexical.tokens, lexical.token_at(*name.offset));
            auto kind = kind_at(previous);
            // A destructor's name stays as it is (`p->~Widget()`,
            // `Widget::~Widget()`); `~mask` is an operator's operand.
            if(kind == clang::tok::tilde) {
                auto before = kind_at(code_before(lexical.tokens, *previous));
                if(before == clang::tok::period || before == clang::tok::arrow ||
                   before == clang::tok::coloncolon) {
                    continue;
                }
            }
            if(kind == clang::tok::coloncolon) {
                auto qualifier = written_qualifier(unit, *name.offset);
                auto spelled = qualifier
                                   ? content.slice(qualifier->begin, qualifier->end - 2).ltrim(':')
                                   : llvm::StringRef();
                if(!reach->block_end && spelled != nominated && decl->getIdentifier()) {
                    brought[decl->getName()] |= llvm::isa<clang::NamespaceDecl>(decl);
                    removable = false;
                }
                continue;
            }
        }
        if(!reach->covers(name.scope, name.seen)) {
            continue;
        }
        auto declared = decl->getDeclName();
        switch(declared.getNameKind()) {
            case clang::DeclarationName::CXXOperatorName: {
                // A call through the operator's symbol finds it by the
                // arguments' namespaces, or by the directive alone.
                const auto* call = name.node->get<clang::CXXOperatorCallExpr>();
                bool associated =
                    call && ranges::any_of(call->arguments(), [&](const auto* arg) {
                        const auto* found = associated_namespace(written_type(arg));
                        return found && found->Equals(
                                            decl->getDeclContext()->getEnclosingNamespaceContext());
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
        if(decl->getAsFunction()) {
            functions.insert(declared.getAsString());
        }
        if(!name.offset ||
           name.reference.kind.is_one_of(RelationKind::Candidate, RelationKind::Guess) ||
           (first_name &&
            unqualified_lookup(name.scope, first_name, {.before_scope = true}) != first)) {
            removable = false;
            continue;
        }
        qualified.push_back(*name.offset);
    }
    // A using-declaration declares the name where the directive stands; the
    // directive's names count as declared in the namespace enclosing both.
    // Between the two, a function's overloads from outside the namespace
    // would no longer be found.
    // A declaration of one of the names in the directive's own scope, which
    // a using-declaration there would conflict with (`using N::value; int
    // value;`).
    auto conflicts = [&](const clang::NamedDecl* decl) {
        return decl->getIdentifier() && brought.contains(decl->getName()) &&
               !llvm::isa<clang::BaseUsingDecl, clang::UsingShadowDecl>(decl) &&
               !(decl->getAsFunction() && functions.contains(decl->getName()));
    };
    bool declared_there = false;
    if(scope->isFunctionOrMethod()) {
        declared_there = ranges::any_of(scope->decls(), [&](const clang::Decl* decl) {
            const auto* named = llvm::dyn_cast<clang::NamedDecl>(decl);
            return named && conflicts(named);
        });
    } else {
        declared_there = ranges::any_of(brought.keys(), [&](llvm::StringRef name) {
            return ranges::any_of(scope->lookup(&context.Idents.get(name)), conflicts);
        });
    }
    // Names the namespace declares past the directive, which it finds.
    bool reopened = ranges::any_of(ns->redecls(), [&](const clang::NamespaceDecl* redecl) {
        return unit.before(directive->getLocation(), redecl->getLocation());
    });
    bool hides_overloads =
        !scope->Encloses(ns) && ranges::any_of(functions.keys(), [&](llvm::StringRef function) {
            return ranges::any_of(unqualified_lookup(scope, &context.Idents.get(function)),
                                  [&](const clang::Decl* found) {
                                      return !declared_in(llvm::cast<clang::NamedDecl>(found), ns);
                                  });
        });

    auto removed = removed_text(content, text->range);
    if(!brought.empty() && !hides_overloads && !reopened && !declared_there) {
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
            .title =
                std::format("Replace 'using namespace {}' with using-declarations", text->spelled),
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
    // `typename` takes a qualified name alone.
    auto qualifier = offset ? written_qualifier(unit, *offset) : std::nullopt;
    const auto& lexical = unit.focus_file().lexical();
    auto keyword =
        qualifier ? code_before(lexical.tokens, lexical.token_at(qualifier->begin)) : std::nullopt;
    if(!qualifier ||
       (keyword && unit.focus_file().kind(lexical.tokens[*keyword]) == clang::tok::kw_typename)) {
        return;
    }
    // The use must find nothing unqualified now, which the using-declaration
    // then brings: a name found already needs none; a function call may
    // find more by its arguments' namespaces.
    if(!unqualified_lookup(&ctx.node.decl_context(), decl->getDeclName()).empty() ||
       (decl->getAsFunction() && argument_dependent(arguments))) {
        return;
    }
    auto spelled = content.slice(qualifier->begin, qualifier->end);
    auto insertion = using_insertion(unit,
                                     ctx.focus_is_header,
                                     qualifier->begin,
                                     &ctx.node.decl_context(),
                                     decl,
                                     spelled);
    if(!insertion) {
        return;
    }
    out.push_back(CodeAction{
        .title = std::format("Add a using-declaration for '{}{}'", spelled, decl->getName()),
        .kind = action_kind::add_using,
        .edits = {std::move(*insertion), {*qualifier, ""}},
    });
}

void drop_qualifiers(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto& lexical = focus.lexical();
    const auto* introducer = ctx.node.get<clang::NamedDecl>();
    auto end = editable_range(unit, introducer->getSourceRange());
    auto reach = reach_of(unit, ctx.node, introducer->getDeclContext());
    if(!end || !reach) {
        return;
    }
    std::vector<TextReplacement> edits;

    // `using ns::Foo;` makes `ns::` redundant where `Foo` finds it. A class
    // qualifier stays: `Base::f()` calls no override, `&Base::f` takes a
    // member pointer.
    if(const auto* declaration = llvm::dyn_cast<clang::UsingDecl>(introducer)) {
        llvm::SmallVector<const clang::Decl*, 2> targets;
        for(const auto* shadow: declaration->shadows()) {
            targets.push_back(entity_of(shadow->getTargetDecl()));
        }
        ranges::sort(targets);
        targets.erase(ranges::unique(targets).begin(), targets.end());
        if(targets.empty() ||
           declaration->getQualifier().getKind() != clang::NestedNameSpecifier::Kind::Namespace) {
            return;
        }
        // Each later name of a target, but in another using-declaration,
        // which needs its qualifier.
        for(auto& name: written_names(unit, end->end)) {
            const auto* decl = name.reference.decl;
            if(!name.offset || name.reference.kind.declares() ||
               llvm::isa_and_present<clang::BaseUsingDecl>(name.node->get<clang::Decl>()) ||
               !reach->covers(name.scope, name.seen) ||
               !ranges::contains(targets, entity_of(decl))) {
                continue;
            }
            // `typename` takes a qualified name alone.
            auto qualifier = written_qualifier(unit, *name.offset);
            auto keyword = qualifier
                               ? code_before(lexical.tokens, lexical.token_at(qualifier->begin))
                               : std::nullopt;
            if(!qualifier ||
               (keyword && focus.kind(lexical.tokens[*keyword]) == clang::tok::kw_typename) ||
               unqualified_lookup(name.scope, decl->getDeclName()) != targets ||
               (decl->getAsFunction() && argument_dependent(call_arguments(unit, *name.node)))) {
                continue;
            }
            edits.push_back({*qualifier, ""});
        }
        drop_repeated(edits);
        if(edits.empty()) {
            return;
        }
        out.push_back(CodeAction{
            .title = std::format("Drop the qualifiers '{}' makes redundant",
                                 content.slice(end->begin, end->end)),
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
        // A declarator's `*`, `&`, `[]` or `()` is its own, not the others' of
        // its statement (`int* a, b;`).
        auto unqualified = type->getUnqualifiedLoc();
        bool declarator_part = unqualified.getAs<clang::PointerTypeLoc>() ||
                               unqualified.getAs<clang::ReferenceTypeLoc>() ||
                               unqualified.getAs<clang::MemberPointerTypeLoc>() ||
                               unqualified.getAs<clang::ArrayTypeLoc>() ||
                               unqualified.getAs<clang::FunctionTypeLoc>() ||
                               unqualified.getAs<clang::ParenTypeLoc>();
        // The declaration the type is written in, through the types around
        // it, which are declarator parts too (`int* const a, b;`).
        const clang::Decl* declared = nullptr;
        for(auto at = entry.parent; at != Semantics::invalid && !declared;
            at = entries[at].parent) {
            declared = entries[at].node.get<clang::Decl>();
            declarator_part |= !declared && entries[at].node.get<clang::TypeLoc>();
        }
        const auto* at = scope_of(unit, entries, i, range->begin);
        auto found = unqualified_lookup(at, alias->getDeclName());
        if(reach->covers(at, range->begin) && found == decltype(found){entity_of(alias)} &&
           !(declarator_part && llvm::isa_and_present<clang::DeclaratorDecl>(declared) &&
             shares_statement(declared))) {
            edits.push_back({*range, alias->getName().str()});
        }
        i = entry.subtree_end;
    }
    drop_repeated(edits);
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
                          bool focus_is_header,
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
        auto insertion = using_insertion(unit,
                                         focus_is_header,
                                         fix.range.begin,
                                         &node->decl_context(),
                                         decl,
                                         corrected);
        if(!insertion) {
            continue;
        }
        out.push_back(CodeAction{
            .title = std::format("Add 'using {}{};'", corrected, name),
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = {std::move(*insertion)},
        });
    }
}

}  // namespace clice::feature::action
