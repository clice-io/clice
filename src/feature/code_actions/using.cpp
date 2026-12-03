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
/// the reference, the node writing it, and the offset of its token, which a
/// name a macro expansion writes has none of.
struct WrittenName {
    Reference reference;
    const SemanticNode* node;
    std::optional<std::uint32_t> offset;
};

/// Every name the focus file writes in `range`, as its token or a macro's
/// expansion shows it there.
std::vector<WrittenName> written_names(CompilationUnit& unit, LocalSourceRange range) {
    auto focus = unit.focus_file();
    std::vector<WrittenName> names;
    for(const auto& entry: unit.get<Semantics>().node_entries()) {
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
            if(!seen || !range.contains(*seen)) {
                continue;
            }
            auto offset = reference.location.isFileID() ? seen : std::nullopt;
            names.push_back({reference, &entry.node, offset});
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

/// Whether qualified lookup in `ns` finds `decl`: a member of it or of
/// its inline namespaces, or one a using-declaration or a using-directive
/// there brings (`namespace api { using detail::Widget; }`).
bool declared_in(clang::Sema& sema, const clang::NamedDecl* decl, const clang::NamespaceDecl* ns) {
    if(ns->InEnclosingNamespaceSetOf(decl->getDeclContext()->getRedeclContext())) {
        return true;
    }
    clang::LookupResult found(sema, decl->getDeclName(), {}, clang::Sema::LookupOrdinaryName);
    found.suppressDiagnostics();
    sema.LookupQualifiedName(found, const_cast<clang::NamespaceDecl*>(ns));
    return ranges::any_of(found, [&](const clang::NamedDecl* each) {
        return entity_of(each) == entity_of(decl);
    });
}

/// Where `using <qualifier><name>;` for `target` goes to bring it into the
/// file scope holding the use at `offset`: after the last using-declaration
/// there before the use, else before the declaration holding the use;
/// wherever it goes, the target is declared already. None in a header's
/// global scope, where it would reach every includer.
std::optional<TextReplacement> using_insertion(CompilationUnit& unit,
                                               bool focus_is_header,
                                               std::uint32_t offset,
                                               const clang::NamedDecl* target,
                                               llvm::StringRef qualifier) {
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
    if(scope->isTranslationUnit() && focus_is_header) {
        return std::nullopt;
    }
    auto declared_at = [&](std::uint32_t at) {
        return unit.before(target->getCanonicalDecl()->getLocation(),
                           unit.create_location(focus.file(), at));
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
    if(after && (!declared_at(*after) ||
                 splits_conditional(focus.lexical(), {*after, lines->range.begin}))) {
        after.reset();
    }
    auto line = std::format("using {}{};", qualifier, target->getDeclName().getAsString());
    if(after) {
        return TextReplacement{
            {*after, *after},
            std::format("{}{}\n", line_indent(content, *after - 1), line)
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

/// Where the scope a declaration the node `node` selects is written in
/// ends: its block, its class or namespace, else the file.
std::optional<std::uint32_t> scope_end(CompilationUnit& unit, const SelectionTree::Node& node) {
    for(const auto* current = node.parent; current; current = current->parent) {
        const auto* decl = current->get<clang::Decl>();
        if(current->get<clang::CompoundStmt>() ||
           llvm::isa_and_present<clang::NamespaceDecl, clang::TagDecl>(decl)) {
            auto range = editable_range(unit, current->source_range());
            return range ? std::optional(range->end) : std::nullopt;
        }
    }
    return static_cast<std::uint32_t>(unit.focus_file().content().size());
}

}  // namespace

void using_directive(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto& lexical = focus.lexical();
    const auto* directive = ctx.node.get<clang::UsingDirectiveDecl>();
    const auto* ns = directive->getNominatedNamespace();
    auto text = directive_text(unit, directive);
    auto end = scope_end(unit, ctx.node);
    // A directive at a header's namespace scope serves its includers too,
    // and one reaching code the preprocessor skipped serves that code: no
    // scan of this file's names sees those uses.
    if(!text || !end ||
       (ctx.focus_is_header && !directive->getDeclContext()->isFunctionOrMethod())) {
        return;
    }
    auto skipped = inactive_regions(unit).regions;
    for(std::size_t i = 0; i + 1 < skipped.size(); i += 2) {
        if(skipped[i] >= text->range.end && skipped[i] < *end) {
            return;
        }
    }

    // The names the directive brings that the file writes unqualified, and
    // the places to qualify. One a macro expansion writes, a dependent
    // call's candidate or a literal operator's keeps the directive from
    // being removed. Operators stay as they are: their operands'
    // namespaces find them.
    llvm::StringMap<bool> brought;
    std::vector<std::uint32_t> qualified;
    bool removable = true;
    auto kind_at = [&](std::optional<std::size_t> index) {
        return index ? focus.kind(lexical.tokens[*index]) : clang::tok::unknown;
    };
    for(auto& name: written_names(unit, {text->range.end, *end})) {
        const auto* decl = name.reference.decl;
        auto declared = decl->getDeclName();
        if(name.reference.kind.declares() || !declared_in(unit.sema(), decl, ns)) {
            continue;
        }
        if(declared.getNameKind() == clang::DeclarationName::CXXLiteralOperatorName) {
            brought[declared.getAsString()] = false;
            removable = false;
            continue;
        }
        if(!declared.isIdentifier()) {
            continue;
        }
        if(name.offset) {
            auto previous = code_before(lexical.tokens, lexical.token_at(*name.offset));
            auto kind = kind_at(previous);
            if(kind == clang::tok::coloncolon) {
                continue;
            }
            // A destructor's name stays as it is (`p->~Widget()`,
            // `Widget::~Widget()`); `~mask` is an operator's operand.
            if(kind == clang::tok::tilde) {
                auto before = kind_at(code_before(lexical.tokens, *previous));
                if(before == clang::tok::period || before == clang::tok::arrow ||
                   before == clang::tok::coloncolon) {
                    continue;
                }
            }
        }
        brought[declared.getAsString()] |= llvm::isa<clang::NamespaceDecl>(decl);
        if(!name.offset ||
           name.reference.kind.is_one_of(RelationKind::Candidate, RelationKind::Guess)) {
            removable = false;
            continue;
        }
        qualified.push_back(*name.offset);
    }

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
        {removed_text(content, text->range), ""}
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
    if(const auto* expr = ctx.node.get<clang::DeclRefExpr>()) {
        if(!expr->hasQualifier()) {
            return;
        }
        decl = expr->getFoundDecl();
        location = expr->getLocation();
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
    auto spelled = content.slice(qualifier->begin, qualifier->end);
    auto insertion = using_insertion(unit, ctx.focus_is_header, qualifier->begin, decl, spelled);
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
    auto content = unit.focus_file().content();
    const auto* introducer = ctx.node.get<clang::NamedDecl>();
    auto range = editable_range(unit, introducer->getSourceRange());
    auto end = scope_end(unit, ctx.node);
    if(!range || !end) {
        return;
    }
    LocalSourceRange reach{range->end, *end};
    std::vector<TextReplacement> edits;

    // `using ns::Foo;` makes `ns::` redundant where `Foo` finds it. A class
    // qualifier stays: `Base::f()` calls no override, `&Base::f` takes a
    // member pointer.
    if(const auto* declaration = llvm::dyn_cast<clang::UsingDecl>(introducer)) {
        if(declaration->getQualifier().getKind() != clang::NestedNameSpecifier::Kind::Namespace) {
            return;
        }
        llvm::SmallVector<const clang::Decl*, 2> targets;
        for(const auto* shadow: declaration->shadows()) {
            targets.push_back(entity_of(shadow->getTargetDecl()));
        }
        // Each later name of a target, but in another using-declaration,
        // which needs its qualifier.
        for(auto& name: written_names(unit, reach)) {
            if(!name.offset || name.reference.kind.declares() ||
               llvm::isa_and_present<clang::BaseUsingDecl>(name.node->get<clang::Decl>()) ||
               !ranges::contains(targets, entity_of(name.reference.decl))) {
                continue;
            }
            if(auto qualifier = written_qualifier(unit, *name.offset)) {
                edits.push_back({*qualifier, ""});
            }
        }
        drop_repeated(edits);
        if(edits.empty()) {
            return;
        }
        out.push_back(CodeAction{
            .title = std::format("Drop the qualifiers '{}' makes redundant",
                                 content.slice(range->begin, range->end)),
            .kind = action_kind::drop_qualifiers,
            .edits = std::move(edits),
        });
        return;
    }

    // `using Y = ns::Foo;` stands for what `ns::Foo` spells.
    const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(introducer);
    auto target = editable_range(unit, alias->getTypeSourceInfo()->getTypeLoc().getSourceRange());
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
        auto written = type ? editable_range(unit, type->getSourceRange()) : std::nullopt;
        if(written && !entry.flags.in_instantiation && reach.contains(written->begin) &&
           compact(content.slice(written->begin, written->end)) == spelled &&
           context.getCanonicalType(type->getType()) == canonical) {
            edits.push_back({*written, alias->getName().str()});
            i = entry.subtree_end;
        } else {
            i += 1;
        }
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
        if(!decl || !decl->getDeclContext()->getRedeclContext()->isNamespace()) {
            continue;
        }
        auto insertion = using_insertion(unit, focus_is_header, fix.range.begin, decl, corrected);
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
