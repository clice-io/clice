module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :index.query.reach;
import :syntax.lexer;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// Extract the unqualified declaration name from an
/// `err_module_unimported_use*` diagnostic message, handling nested types
/// (`ns::Outer<int>::Inner`) and char-literal NTTPs (`Fixed<'x'>`).
std::optional<std::string> unimported_subject(const Diagnostic& diagnostic) {
    llvm::StringRef message = diagnostic.message;
    auto end = message.find("' must be ");
    if(end == llvm::StringRef::npos) {
        return std::nullopt;
    }
    auto prefix = message.take_front(end);
    std::size_t search_from = 0;
    if(diagnostic.id.value == clang::diag::err_module_unimported_use_header) {
        auto semi = prefix.find("; ");
        if(semi == llvm::StringRef::npos) {
            return std::nullopt;
        }
        search_from = semi + 2;
    }
    auto open = prefix.find('\'', search_from);
    if(open == llvm::StringRef::npos) {
        return std::nullopt;
    }
    auto subject = prefix.drop_front(open + 1);
    std::string stripped;
    stripped.reserve(subject.size());
    int depth = 0;
    bool in_char = false;
    for(std::size_t i = 0; i < subject.size(); i += 1) {
        char c = subject[i];
        if(in_char) {
            if(c == '\\' && i + 1 < subject.size()) {
                i += 1;
            } else if(c == '\'') {
                in_char = false;
            }
            continue;
        }
        if(depth > 0 && c == '\'') {
            in_char = true;
        } else if(c == '<') {
            depth += 1;
        } else if(c == '>' && depth > 0) {
            depth -= 1;
        } else if(depth == 0) {
            stripped.push_back(c);
        }
    }
    llvm::StringRef clean = stripped;
    if(auto sep = clean.rfind("::"); sep != llvm::StringRef::npos) {
        clean = clean.drop_front(sep + 2);
    }
    return clean.str();
}

/// Whether `diagnostic` diagnoses a name as unresolved or unimported; for
/// `err_module_unimported_use*`, checks the subject against the token at
/// `diagnostic.range` so incomplete-type definition diagnostics placed on
/// a variable name (`HiddenType size;`) are ignored.
bool unresolved_name(const Diagnostic& diagnostic, llvm::StringRef content) {
    namespace diag = clang::diag;
    switch(diagnostic.id.value) {
        case diag::err_undeclared_var_use:
        case diag::err_undeclared_var_use_suggest:
        case diag::err_undeclared_use:
        case diag::err_undeclared_use_suggest:
        case diag::err_unknown_typename:
        case diag::err_unknown_typename_suggest:
        case diag::err_unknown_type_or_class_name_suggest:
        case diag::err_unknown_nested_typename_suggest:
        case diag::err_no_member:
        case diag::err_no_member_suggest:
        case diag::err_no_member_template:
        case diag::err_no_member_template_suggest:
        case diag::err_no_template:
        case diag::err_no_template_suggest:
        case diag::err_typename_nested_not_found:
        case diag::err_expected_class_or_namespace: return true;
        case diag::err_module_unimported_use:
        case diag::err_module_unimported_use_header:
        case diag::err_module_unimported_use_multiple: {
            auto subject = unimported_subject(diagnostic);
            return subject &&
                   *subject == content.slice(diagnostic.range.begin, diagnostic.range.end);
        }
        default: return false;
    }
}

bool decl_matches_diagnostic(std::uint32_t diag_id, const clang::NamedDecl* member) {
    const auto* underlying = member->getUnderlyingDecl();
    namespace diag = clang::diag;
    switch(diag_id) {
        case diag::err_unknown_typename:
        case diag::err_unknown_typename_suggest:
        case diag::err_unknown_type_or_class_name_suggest:
        case diag::err_unknown_nested_typename_suggest:
        case diag::err_typename_nested_not_found: return llvm::isa<clang::TypeDecl>(underlying);
        case diag::err_no_template:
        case diag::err_no_template_suggest:
        case diag::err_no_member_template:
        case diag::err_no_member_template_suggest:
            return llvm::isa<clang::ClassTemplateDecl, clang::TypeAliasTemplateDecl>(underlying);
        case diag::err_undeclared_var_use:
        case diag::err_undeclared_var_use_suggest:
        case diag::err_undeclared_use:
        case diag::err_undeclared_use_suggest:
            return llvm::isa<clang::ValueDecl, clang::FunctionTemplateDecl>(underlying);
        default: return true;
    }
}

/// Whether `std::<name>` is already visibly declared before `at`, matching
/// `diag_id`'s expected declaration kind, from this TU (including its own
/// GMF or preamble PCH) or an explicit import in `importer` (ignoring hidden
/// GMF decls and clang's implicit error-recovery imports).
bool visible_in_std(CompilationUnit& unit,
                    llvm::StringRef name,
                    std::uint32_t at,
                    std::uint32_t diag_id,
                    const std::optional<Importer>& importer) {
    auto& context = unit.context();
    auto& sema = unit.sema();
    auto use_loc = unit.focus_file().location(at);
    auto* ident = &context.Idents.get(name);
    for(auto* decl: context.getTranslationUnitDecl()->lookup(&context.Idents.get("std"))) {
        auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(decl);
        if(!ns) {
            continue;
        }
        clang::LookupResult found(sema, ident, use_loc, clang::Sema::LookupOrdinaryName);
        found.suppressDiagnostics();
        if(!sema.LookupQualifiedName(found, ns)) {
            continue;
        }
        for(const auto* member: found) {
            if(!decl_matches_diagnostic(diag_id, member)) {
                continue;
            }
            for(const auto* redecl: member->redecls()) {
                auto loc = redecl->getLocation();
                if(loc.isInvalid()) {
                    continue;
                }
                if(!unit.imported(unit.file_id(loc))) {
                    if(unit.before(loc, use_loc)) {
                        return true;
                    }
                    continue;
                }
                const auto* mod = redecl->getOwningModule();
                auto ownership = redecl->getModuleOwnershipKind();
                if(mod && (mod->isNamedModule() || mod->isImplicitGlobalModule()) &&
                   (ownership == clang::Decl::ModuleOwnershipKind::Visible ||
                    ownership == clang::Decl::ModuleOwnershipKind::VisibleWhenImported) &&
                   importer &&
                   importer->imports_reach(mod->getTopLevelModule()->getFullModuleName())) {
                    return true;
                }
            }
        }
    }
    return false;
}

/// The qualified name around the token at `offset`: the identifiers a
/// chain of `::` joins, the last one being the name looked up.
struct QualifiedName {
    std::string scope;
    std::string name;
    /// Whether the chain opens with a global `::` qualifier (`::uint64_t`).
    bool global = false;
    /// The chain's span in the focus file.
    LocalSourceRange range;
    /// The number of arguments of the call the name is the callee of.
    std::optional<std::size_t> arguments;
};

/// The number of arguments of the argument list `tokens` open; nullopt
/// when they open none, it is never closed, a bracket in it is closed by
/// another kind, or it holds a `<`: the text alone cannot tell a less-than
/// from a template argument list, whose commas separate no arguments.
std::optional<std::size_t> call_arguments(llvm::ArrayRef<Token> tokens) {
    auto code =
        views::filter(tokens, [](const Token& token) { return token.kind != clang::tok::comment; });
    if(code.begin() == code.end() || code.begin()->kind != clang::tok::l_paren) {
        return std::nullopt;
    }
    std::size_t seen = 0;
    std::size_t commas = 0;
    llvm::SmallVector<clang::tok::TokenKind, 4> closers;
    for(const auto& token: code) {
        seen += 1;
        switch(token.kind) {
            case clang::tok::l_paren: closers.push_back(clang::tok::r_paren); break;
            case clang::tok::l_square: closers.push_back(clang::tok::r_square); break;
            case clang::tok::l_brace: closers.push_back(clang::tok::r_brace); break;
            case clang::tok::r_paren:
            case clang::tok::r_square:
            case clang::tok::r_brace:
                if(closers.pop_back_val() != token.kind) {
                    return std::nullopt;
                }
                if(closers.empty()) {
                    return seen == 2 ? 0 : commas + 1;
                }
                break;
            case clang::tok::comma:
                if(closers.size() == 1) {
                    commas += 1;
                }
                break;
            case clang::tok::less: return std::nullopt;
            default: break;
        }
    }
    return std::nullopt;
}

/// Whether the token at `end` ends a non-identifier nested-name-specifier
/// (`Box<int>::`, `Box<Foo<int>>::`, `decltype(x)::`) rather than a statement
/// or expression before a global `::` (`if (b) ::f()`, `template<class T> ::T`).
bool is_type_qualifier(FocusFile& focus, llvm::ArrayRef<Token> tokens, std::size_t end) {
    auto kind = focus.kind(tokens[end]);
    if(kind == clang::tok::r_paren) {
        int depth = 1;
        for(auto i = code_before(tokens, end); i; i = code_before(tokens, *i)) {
            auto k = focus.kind(tokens[*i]);
            if(k == clang::tok::r_paren) {
                depth += 1;
            } else if(k == clang::tok::l_paren) {
                depth -= 1;
                if(depth == 0) {
                    auto before = code_before(tokens, *i);
                    return before && focus.kind(tokens[*before]) == clang::tok::kw_decltype;
                }
            }
        }
        return false;
    }
    if(kind == clang::tok::greater || kind == clang::tok::greatergreater) {
        int angles = kind == clang::tok::greatergreater ? 2 : 1;
        int parens = 0;
        for(auto i = code_before(tokens, end); i; i = code_before(tokens, *i)) {
            auto k = focus.kind(tokens[*i]);
            if(k == clang::tok::r_paren) {
                parens += 1;
            } else if(k == clang::tok::l_paren) {
                if(parens == 0) {
                    return false;
                }
                parens -= 1;
            } else if(parens > 0) {
                continue;
            } else if(k == clang::tok::semi || k == clang::tok::l_brace ||
                      k == clang::tok::r_brace) {
                return false;
            } else if(k == clang::tok::greater) {
                angles += 1;
            } else if(k == clang::tok::greatergreater) {
                angles += 2;
            } else if(k == clang::tok::less) {
                angles -= 1;
                if(angles <= 0) {
                    auto before = code_before(tokens, *i);
                    return before && focus.kind(tokens[*before]) == clang::tok::identifier;
                }
            }
        }
        return false;
    }
    return false;
}

/// None for a member named through `.`, `->`, or a non-identifier `::`
/// qualifier (`Box<int>::foo`, `decltype(x)::foo`).
std::optional<QualifiedName>
    qualified_name_at(CompilationUnit& unit,
                      std::uint32_t offset,
                      std::uint32_t max_end = std::numeric_limits<std::uint32_t>::max()) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto tokens = focus.tokens().spelled();
    // The token under the cursor, else the one the cursor sits right
    // after: editors ask at either end of a name.
    auto it = ranges::partition_point(tokens, [&](const Token& token) {
        return token.range.end <= offset;
    });
    auto names = [&](auto token) {
        return token != tokens.end() && token->range.begin <= offset &&
               focus.kind(*token) == clang::tok::identifier;
    };
    if(!names(it) && it != tokens.begin() && std::prev(it)->range.end == offset) {
        --it;
    }
    if(!names(it)) {
        return std::nullopt;
    }
    auto is = [&](std::optional<std::size_t> i, TokenKind kind) {
        return i && focus.kind(tokens[*i]) == kind;
    };
    llvm::SmallVector<std::size_t, 4> components{static_cast<std::size_t>(it - tokens.begin())};
    for(auto scope = code_before(tokens, components.front());
        is(scope, clang::tok::coloncolon) &&
        is(code_before(tokens, *scope), clang::tok::identifier);
        scope = code_before(tokens, components.front())) {
        components.insert(components.begin(), *code_before(tokens, *scope));
    }
    auto access = code_before(tokens, components.front());
    if(is(access, clang::tok::kw_template)) {
        access = code_before(tokens, *access);
    }
    if(is(access, clang::tok::period) || is(access, clang::tok::arrow)) {
        return std::nullopt;
    }
    bool global = false;
    if(is(access, clang::tok::coloncolon)) {
        auto before = code_before(tokens, *access);
        if(before && is_type_qualifier(focus, tokens, *before)) {
            return std::nullopt;
        }
        global = true;
    }
    for(auto scope = code_after(tokens, components.back());
        is(scope, clang::tok::coloncolon) &&
        is(code_after(tokens, *scope), clang::tok::identifier) &&
        tokens[*code_after(tokens, *scope)].range.end <= max_end;
        scope = code_after(tokens, components.back())) {
        components.push_back(*code_after(tokens, *scope));
    }
    QualifiedName result;
    for(auto i: llvm::ArrayRef(components).drop_back()) {
        result.scope += tokens[i].text(content);
        result.scope += "::";
    }
    const auto& first = tokens[components.front()];
    const auto& last = tokens[components.back()];
    result.name = last.text(content).str();
    result.global = global;
    result.range = {first.range.begin, last.range.end};
    result.arguments = call_arguments(tokens.drop_front(components.back() + 1));
    return result;
}

/// The header of a standard function the mapping leaves out because its
/// overloads live in different headers, told apart as include-cleaner does,
/// by the number of arguments of the call.
std::optional<clang::tooling::stdlib::Header>
    overloaded_standard_header(llvm::StringRef scope, const QualifiedName& name) {
    struct Overload {
        llvm::StringRef name;
        std::size_t arguments;
        llvm::StringRef header;
    };

    if(scope.empty()) {
        if(name.name == "remove" && name.arguments == 1) {
            return clang::tooling::stdlib::Header::named("<cstdio>");
        }
        return std::nullopt;
    }
    if(scope != "std::") {
        return std::nullopt;
    }
    constexpr std::array overloads = {
        Overload{"move",   1, "<utility>"  },
        Overload{"move",   3, "<algorithm>"},
        Overload{"move",   4, "<algorithm>"},
        Overload{"remove", 1, "<cstdio>"   },
        Overload{"remove", 3, "<algorithm>"},
    };
    for(const auto& overload: overloads) {
        if(overload.name == name.name && overload.arguments == name.arguments) {
            return clang::tooling::stdlib::Header::named(overload.header);
        }
    }
    return std::nullopt;
}

/// The start of the line after the comments opening the file, up to the
/// last one a blank line sets apart from what follows: a license header,
/// not the comment of the first declaration. 0 when there is none.
std::uint32_t after_leading_comments(llvm::StringRef content, const LexicalInfo& lexical) {
    std::uint32_t offset = 0;
    auto& tokens = lexical.tokens;
    for(std::size_t index = 0; index < tokens.size() && tokens[index].kind == clang::tok::comment;
        index += 1) {
        auto end = tokens[index].range.end;
        auto next = index + 1 < tokens.size() ? tokens[index + 1].range.begin
                                              : static_cast<std::uint32_t>(content.size());
        if(content.slice(end, next).count('\n') > 1) {
            offset = line_end(content, end);
        }
    }
    return offset;
}

/// Where the line of the `module;` opening the global module fragment
/// ends, the comments it runs on to included, when the file opens with one.
std::optional<std::uint32_t> fragment_end(const LexicalInfo& lexical) {
    if(lexical.modules.empty() ||
       lexical.modules.front().kind != LexicalInfo::ModuleDeclaration::Kind::GlobalFragment) {
        return std::nullopt;
    }
    auto rest = llvm::ArrayRef(lexical.tokens)
                    .drop_front(lexical.token_at(lexical.modules.front().keyword.end));
    return ranges::find_if(rest, &Token::is_eod)->range.begin;
}

/// Where the code of the file starts: its first token that is neither a
/// comment, a directive's nor of the `module;` opening the global module
/// fragment.
std::uint32_t code_begin(llvm::StringRef content, const LexicalInfo& lexical) {
    auto fragment = fragment_end(lexical).value_or(0);
    auto directive = lexical.directives.begin();
    for(std::uint32_t index = 0; index < lexical.tokens.size(); index += 1) {
        if(directive != lexical.directives.end() && index == directive->first) {
            index = directive->last;
            ++directive;
            continue;
        }
        const auto& token = lexical.tokens[index];
        if(token.kind != clang::tok::comment && !token.is_eod() && token.range.end > fragment) {
            return token.range.begin;
        }
    }
    return static_cast<std::uint32_t>(content.size());
}

/// Whether the focus file of `unit` is a unit of a named module: a line
/// starting with `module` declares one only in a module unit, and a header
/// compiled in its includer's context is none, whatever the includer is.
bool is_module_unit(CompilationUnit& unit) {
    return unit.is_named_module() &&
           ranges::contains(unit.focus_file().lexical().modules,
                            LexicalInfo::ModuleDeclaration::Kind::Declaration,
                            &LexicalInfo::ModuleDeclaration::kind);
}

}  // namespace

/// After the last `#include` of the file's leading directives — those
/// before its first declaration — at the file's own level: outside every
/// conditional, or directly inside its include guard. An include under
/// `#if FEATURE`, inside `extern "C"` or a type body, or trailing the
/// code (an X-macro list, a `.tpp` body) is no place for one that must
/// always apply. Without one, after the leading `#pragma once`, the
/// guard's `#define` or the `module;` opening the global module fragment,
/// else after the comments opening the file. A module unit without that
/// fragment opens it there: no include may follow the module declaration.
/// Only a guard enclosing the whole file is one (LexicalInfo::IncludeGuard);
/// a leading `#ifndef _GNU_SOURCE` block is not. The text's lexical scan
/// rather than the compile's directives: the preamble's are compiled into
/// the PCH and never reach this AST.
IncludeInsertion include_insertion(llvm::StringRef content,
                                   const LexicalInfo& lexical,
                                   bool module_unit) {
    using Kind = LexicalInfo::Directive::Kind;

    /// The anchors at one conditional depth: the file's own level, and
    /// the level directly inside the include guard.
    struct Level {
        std::optional<std::uint32_t> include;
        std::optional<std::uint32_t> prologue;
    };

    std::array<Level, 2> levels;
    auto fragment = fragment_end(lexical);
    if(fragment) {
        levels[0].prologue = line_end(content, *fragment);
    }
    auto& guard = lexical.include_guard;
    auto code = code_begin(content, lexical);
    for(auto [index, directive]: views::enumerate(lexical.directives)) {
        if(directive.range.begin >= code) {
            break;
        }
        auto anchor = line_end(content, directive.range.end);
        if(guard && static_cast<std::size_t>(index) == guard->definition) {
            levels[1].prologue = anchor;
        } else if(directive.depth < levels.size() && directive.kind == Kind::Include) {
            levels[directive.depth].include = anchor;
        } else if(directive.depth < levels.size() && directive.kind == Kind::PragmaOnce) {
            levels[directive.depth].prologue = anchor;
        }
    }
    if(!fragment && module_unit) {
        return {.offset = after_leading_comments(content, lexical), .opens_fragment = true};
    }
    const auto& level = levels[guard ? 1 : 0];
    if(auto anchor = level.include ? level.include : level.prologue) {
        return {.offset = *anchor};
    }
    return {.offset = after_leading_comments(content, lexical)};
}

IncludeInsertion include_insertion(CompilationUnit& unit) {
    auto focus = unit.focus_file();
    return include_insertion(focus.content(), focus.lexical(), is_module_unit(unit));
}

std::optional<TextReplacement> utility_include(CompilationUnit& unit, clang::SourceLocation at) {
    auto& context = unit.context();
    for(auto* decl: context.getTranslationUnitDecl()->lookup(&context.Idents.get("std"))) {
        auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(decl);
        if(ns && ranges::any_of(ns->lookup(&context.Idents.get("move")), [&](const auto* move) {
               auto loc = move->getLocation();
               return loc.isValid() && unit.before(loc, at);
           })) {
            return std::nullopt;
        }
    }
    auto insertion = include_insertion(unit);
    return TextReplacement{
        {insertion.offset, insertion.offset},
        insertion.text("<utility>")
    };
}

std::uint32_t import_insertion(llvm::StringRef content, const clang::LangOptions& options) {
    std::uint32_t anchor = 0;
    bool fragment = false;
    bool declared = false;
    // An import inside a conditional block moves the anchor past the block:
    // the next one would be as conditional.
    std::uint32_t depth = 0;
    bool held = false;
    Lexer lexer(content, options);
    for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
        // The lexer ends a module declaration's line as it ends a directive.
        if(token.is_eod()) {
            continue;
        }
        if(token.is_directive_hash()) {
            using enum LexicalInfo::Directive::Kind;
            auto keyword = lexer.advance();
            auto kind = directive_kind(keyword.is_eod() ? "" : keyword.text(content), "");
            auto next = keyword;
            while(!next.is_eod() && !next.is_eof()) {
                next = lexer.advance();
            }
            auto end = line_end(content, next.range.begin);
            if(kind == If) {
                depth += 1;
            } else if(kind == EndIf && depth > 0) {
                depth -= 1;
                if(depth == 0 && held) {
                    anchor = end;
                    held = false;
                }
            }
            // A module unit's directives before its declaration are in its
            // global module fragment, where no import may go.
            if(!fragment && !declared) {
                anchor = end;
            }
            continue;
        }
        auto text = token.text(content);
        if(text == "export") {
            token = lexer.advance();
            text = token.text(content);
        }
        if(text != "module" && text != "import") {
            break;
        }
        auto next = lexer.advance();
        if(text == "module" && next.kind == clang::tok::semi) {
            fragment = true;
            continue;
        }
        while(next.kind != clang::tok::semi && !next.is_eof()) {
            next = lexer.advance();
        }
        declared |= text == "module";
        if(depth > 0) {
            held = true;
        } else {
            anchor = line_end(content, next.range.end);
        }
    }
    return anchor;
}

std::optional<Importer> importer_of(CompilationUnit& unit, std::optional<std::uint32_t> before) {
    bool named = is_module_unit(unit);
    if(!unit.lang_options().CPlusPlusModules || (unit.is_named_module() && !named)) {
        return std::nullopt;
    }
    auto before_loc = before ? std::optional(unit.focus_file().location(*before)) : std::nullopt;
    auto precedes = [&](clang::SourceLocation loc) {
        return loc.isValid() && (!before_loc || unit.before(loc, *before_loc));
    };

    auto own = named ? unit.module_name() : llvm::StringRef();
    auto own_primary = own.split(':').first;
    llvm::SmallVector<const clang::Module*, 8> worklist;
    bool has_import = false;
    for(const auto* import: unit.context().local_imports()) {
        const auto* mod = import->getImportedModule();
        if(!mod) {
            continue;
        }
        if(import->isImplicit()) {
            // A module implementation unit (`module M;`) implicitly imports its
            // primary interface; other implicit imports come from clang's error
            // recovery (`Sema::createImplicitModuleImportForErrorRecovery`).
            if(named && own == own_primary && mod->getFullModuleName() == own &&
               precedes(import->getLocation())) {
                worklist.push_back(mod);
            }
            continue;
        }
        has_import = true;
        if(precedes(import->getLocation())) {
            worklist.push_back(mod);
        }
    }

    // Also include modules made visible by a preamble or external PCH; error
    // recovery imports never touch Preprocessor::VisibleModules.
    auto& pp = unit.preprocessor();
    for(const auto& entry: pp.getHeaderSearchInfo().getModuleMap().modules()) {
        auto* mod = entry.getValue();
        if(!mod || !mod->isNamedModule() || mod->getFullModuleName() == own) {
            continue;
        }
        if(auto loc = pp.getModuleImportLoc(mod); loc.isValid()) {
            has_import = true;
            if(precedes(loc)) {
                worklist.push_back(mod);
            }
        }
    }

    std::vector<std::string> imported;
    llvm::SmallDenseSet<const clang::Module*, 8> visited;
    while(!worklist.empty()) {
        const auto* current = worklist.pop_back_val();
        if(!current || !visited.insert(current).second) {
            continue;
        }
        auto name = current->getFullModuleName();
        if(!name.empty() && name != own && !ranges::contains(imported, name)) {
            imported.push_back(name);
        }
        // A unit of the same module (primary interface or imported partition)
        // shares both its `Imports` and its `Exports` (`SemaModule.cpp`).
        if(named && llvm::StringRef(name).split(':').first == own_primary) {
            worklist.append(current->Imports.begin(), current->Imports.end());
        }
        llvm::SmallVector<clang::Module*, 4> exported;
        current->getExportedModules(exported);
        worklist.append(exported.begin(), exported.end());
    }
    return Importer{
        .uses_modules = named || has_import,
        .module = named ? own.str() : "",
        .imported = std::move(imported),
    };
}

std::optional<std::string> import_line(const index::ModuleReach& reach, const Importer& importer) {
    if(reach.module.empty() || !(reach.module_only || importer.uses_modules) ||
       importer.imports_reach(reach.module)) {
        return std::nullopt;
    }
    auto [primary, partition] = llvm::StringRef(reach.module).split(':');
    if(primary != llvm::StringRef(importer.module).split(':').first) {
        return std::format("import {};\n", primary);
    }
    if(!partition.empty() && reach.module != importer.module) {
        return std::format("import :{};\n", partition);
    }
    return std::nullopt;
}

void add_include(CompilationUnit& unit, LocalSourceRange selection, std::vector<CodeAction>& out) {
    namespace stdlib = clang::tooling::stdlib;
    auto name = qualified_name_at(unit, selection.begin);
    if(!name) {
        return;
    }
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto diagnostics = unit.diagnostics();
    auto matched = ranges::find_if(diagnostics, [&](const Diagnostic& diagnostic) {
        return focus.contains(diagnostic.fid) && diagnostic.range.valid() &&
               unresolved_name(diagnostic, content) && diagnostic.range.intersects(name->range);
    });
    if(matched == diagnostics.end()) {
        return;
    }
    // When an unimported-use diagnostic sits on a qualifier (`&myns::Widget::x`
    // or `Helper::Inner`), look up the prefix ending at that qualifier rather
    // than the trailing member name.
    if((matched->id.value == clang::diag::err_module_unimported_use ||
        matched->id.value == clang::diag::err_module_unimported_use_header ||
        matched->id.value == clang::diag::err_module_unimported_use_multiple) &&
       matched->range.end < name->range.end) {
        name = qualified_name_at(unit, matched->range.begin, matched->range.end);
        if(!name) {
            return;
        }
        name->arguments.reset();
    }

    auto& dialect = unit.lang_options();
    UnresolvedNameRequest reaching{
        .scope = name->scope,
        .name = name->name,
        .absolute = name->global,
        .insertion = include_insertion(unit),
        .importer = importer_of(unit, name->range.begin),
        .import_offset = import_insertion(content, dialect),
    };

    auto language = dialect.CPlusPlus ? stdlib::Lang::CXX : stdlib::Lang::C;
    if(name->scope.empty() && !name->global && language == stdlib::Lang::CXX) {
        std::string qualified = std::format("std::{}", name->name);
        bool clang_fixes_to_std = ranges::any_of(unit.diagnostics(), [&](const Diagnostic& diag) {
            return focus.contains(diag.fid) && diag.range.intersects(name->range) &&
                   diag.fix.size() == 1 && diag.fix.front().range == name->range &&
                   diag.fix.front().text == qualified;
        });
        if(!clang_fixes_to_std && visible_in_std(unit,
                                                 name->name,
                                                 name->range.begin,
                                                 matched->id.value,
                                                 reaching.importer)) {
            out.push_back(CodeAction{
                .title = std::format("Change '{}' to '{}'", name->name, qualified),
                .kind = protocol::CodeActionKind::QuickFix,
                .edits = {{name->range, std::move(qualified)}},
            });
        }
    }

    llvm::SmallVector<llvm::StringRef, 2> scopes;
    if(!name->scope.empty()) {
        scopes.push_back(name->scope);
    } else if(language == stdlib::Lang::CXX && !name->global) {
        // Check global scope first so C names (`uint64_t`) resolve in global
        // scope (`std.compat`), not `std::` (`std`).
        scopes = {"", "std::"};
    } else {
        scopes.push_back("");
    }
    for(auto scope: scopes) {
        auto symbol = stdlib::Symbol::named(scope, name->name, language);
        auto header = symbol ? symbol->header() : overloaded_standard_header(scope, *name);
        if(!header) {
            continue;
        }
        auto standard = reaching;
        standard.scope = scope.str();
        standard.inferred_scope = name->scope.empty() && !scope.empty();
        standard.standard_header = header->name().str();
        if(language == stdlib::Lang::CXX) {
            if(!scope.empty()) {
                standard.standard_module = "std";
            } else if((stdlib::Symbol::named("std::", name->name, language) ||
                       overloaded_standard_header("std::", *name)) &&
                      header->name().starts_with("<c")) {
                standard.standard_module = "std.compat";
            }
        }
        out.push_back(CodeAction{
            .kind = protocol::CodeActionKind::QuickFix,
            .index = std::move(standard),
        });
        // A standard library name spelled with its namespace: the index
        // knows no better header, only the library's internal ones.
        if(!name->scope.empty()) {
            return;
        }
        reaching.skip_toolchain_scope = scope.str();
        break;
    }

    out.push_back(CodeAction{
        .kind = protocol::CodeActionKind::QuickFix,
        .index = std::move(reaching),
    });
}

}  // namespace clice::feature::action
