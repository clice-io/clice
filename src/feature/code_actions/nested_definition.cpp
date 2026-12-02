module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.display;
import :semantic.selection;
import :support.text;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// A function definition the parser skipped, as its tokens spell it: from
/// the start of its statement through the brace closing its body.
struct Skipped {
    LocalSourceRange range;

    /// The indexes of its first token, the token naming it, the parentheses
    /// of its parameter list and the braces of its body.
    std::size_t first;
    std::size_t name;
    std::size_t open;
    std::size_t close;
    std::size_t body;
    std::size_t end;
};

/// The definition whose body the brace at token `body` opens: back to
/// the end of the statement before it, forward to the matching brace. Its
/// parameter list is the last parenthesis at its own level before a
/// trailing return type that follows an identifier: past the angle
/// brackets of `std::function<Signature(int)> f(int)`, before those of
/// `noexcept(true)`. None when brackets do not balance, the name is no
/// plain identifier (`int (*f(int))(double)`, an operator, `S::f`), a
/// statement holds it (`if (c) void f() {}`), or a directive lies in
/// between.
std::optional<Skipped> skipped_at(CompilationUnit& unit, std::size_t body) {
    auto focus = unit.focus_file();
    const auto& lexical = focus.lexical();
    llvm::ArrayRef<Token> tokens = lexical.tokens;
    auto kind = [&](std::size_t index) {
        return focus.kind(tokens[index]);
    };

    std::size_t end = body;
    for(std::int32_t depth = 0; end < tokens.size(); end += 1) {
        if(kind(end) == clang::tok::l_brace) {
            depth += 1;
        } else if(kind(end) == clang::tok::r_brace) {
            depth -= 1;
            if(depth == 0) {
                break;
            }
        }
    }
    if(end == tokens.size()) {
        return std::nullopt;
    }

    // Back to the statement's start, each parenthesis at the declaration's
    // own level with the one closing it, latest first.
    std::size_t first = body;
    llvm::SmallVector<std::size_t, 4> closing;
    llvm::SmallVector<std::pair<std::size_t, std::size_t>, 4> groups;
    while(auto previous = code_before(tokens, first)) {
        auto token = kind(*previous);
        if(token == clang::tok::r_paren || token == clang::tok::r_square) {
            closing.push_back(*previous);
        } else if(token == clang::tok::l_paren || token == clang::tok::l_square) {
            if(closing.empty()) {
                return std::nullopt;
            }
            auto close = closing.pop_back_val();
            if(closing.empty() && token == clang::tok::l_paren) {
                groups.emplace_back(*previous, close);
            }
        } else if(closing.empty() && (token == clang::tok::semi || token == clang::tok::l_brace ||
                                      token == clang::tok::r_brace || token == clang::tok::colon)) {
            break;
        }
        first = *previous;
    }
    if(!closing.empty() || first == body) {
        return std::nullopt;
    }
    for(auto index = first; index < body; index += 1) {
        switch(kind(index)) {
            case clang::tok::kw_if:
            case clang::tok::kw_else:
            case clang::tok::kw_while:
            case clang::tok::kw_for:
            case clang::tok::kw_do:
            case clang::tok::kw_switch:
            case clang::tok::kw_return:
            case clang::tok::kw_co_return:
            case clang::tok::kw_case:
            case clang::tok::kw_default:
            case clang::tok::kw_try: return std::nullopt;
            default: break;
        }
    }
    auto arrow = first;
    while(arrow < body && kind(arrow) != clang::tok::arrow) {
        arrow += 1;
    }
    for(auto [open, close]: groups) {
        auto name = code_before(tokens, open);
        if(close > arrow || !name || *name < first || kind(*name) != clang::tok::identifier) {
            continue;
        }
        if(auto qualifier = code_before(tokens, *name);
           qualifier && *qualifier >= first && kind(*qualifier) == clang::tok::coloncolon) {
            return std::nullopt;
        }
        LocalSourceRange range{tokens[first].range.begin, tokens[end].range.end};
        if(ranges::any_of(lexical.directives, [&](const auto& directive) {
               return range.contains(directive.range.begin);
           })) {
            return std::nullopt;
        }
        return Skipped{range, first, *name, open, close, body, end};
    }
    return std::nullopt;
}

/// Whether all between the parameters and the body is `noexcept` and a
/// trailing return type, which a function outside a class and a lambda
/// both take; not a member's `const`, nor a `requires`.
bool plain_trailing(CompilationUnit& unit, const Skipped& skipped) {
    auto focus = unit.focus_file();
    llvm::ArrayRef<Token> tokens = focus.lexical().tokens;
    auto after = code_after(tokens, skipped.close);
    if(after && focus.kind(tokens[*after]) == clang::tok::kw_noexcept) {
        after = code_after(tokens, *after);
        if(after && focus.kind(tokens[*after]) == clang::tok::l_paren) {
            for(std::int32_t depth = 0; after; after = code_after(tokens, *after)) {
                auto kind = focus.kind(tokens[*after]);
                depth += kind == clang::tok::l_paren ? 1 : kind == clang::tok::r_paren ? -1 : 0;
                if(depth == 0) {
                    break;
                }
            }
            after = after ? code_after(tokens, *after) : std::nullopt;
        }
    }
    return after && (*after == skipped.body || focus.kind(tokens[*after]) == clang::tok::arrow);
}

/// The definition as a lambda bound to a variable of its name, capturing
/// by reference what it names of the scope it stands in when it names any
/// (a lambda capturing nothing converts to a function pointer, as the
/// function did): `static int f(int x) noexcept { ... }` is `auto f =
/// [&](int x) noexcept -> int { ... };`. None for a specifier no lambda
/// takes (`virtual`, an attribute).
std::optional<std::string> as_lambda(CompilationUnit& unit, const Skipped& skipped, bool captures) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    llvm::ArrayRef<Token> tokens = focus.lexical().tokens;
    auto text = [&](std::size_t from, std::size_t to) {
        return content.slice(tokens[from].range.begin, tokens[to].range.end);
    };
    std::string specifiers;
    std::optional<std::size_t> type_begin;
    for(auto index = skipped.first; index < skipped.name; index += 1) {
        switch(focus.kind(tokens[index])) {
            case clang::tok::comment: continue;
            case clang::tok::kw_static:
            case clang::tok::kw_inline:
            case clang::tok::kw_extern:
            case clang::tok::kw_constexpr:
            case clang::tok::kw_consteval:
                if(type_begin) {
                    return std::nullopt;
                }
                if(focus.kind(tokens[index]) == clang::tok::kw_constexpr ||
                   focus.kind(tokens[index]) == clang::tok::kw_consteval) {
                    specifiers += ' ';
                    specifiers += tokens[index].text(content);
                }
                continue;
            case clang::tok::kw_virtual:
            case clang::tok::kw_explicit:
            case clang::tok::kw_friend:
            case clang::tok::kw_template:
            case clang::tok::kw_typedef:
            case clang::tok::kw_thread_local:
            case clang::tok::kw_alignas:
            case clang::tok::kw___attribute:
            case clang::tok::l_square: return std::nullopt;
            default:
                if(!type_begin) {
                    type_begin = index;
                }
        }
    }
    auto name = skipped.name;
    if(!type_begin) {
        return std::nullopt;
    }
    auto type = text(*type_begin, *code_before(tokens, name));
    auto trailing = skipped.close + 1 < skipped.body
                        ? text(skipped.close + 1, *code_before(tokens, skipped.body)).str()
                        : std::string();
    std::string result = std::format("auto {} = {}{}{}",
                                     tokens[name].text(content),
                                     captures ? "[&]" : "[]",
                                     text(skipped.open, skipped.close),
                                     specifiers);
    if(!trailing.empty()) {
        result += ' ';
        result += trailing;
    }
    if(type != "auto" && !llvm::StringRef(trailing).contains("->")) {
        result += std::format(" -> {}", type);
    }
    result += ' ';
    result += text(skipped.body, skipped.end);
    result += ';';
    return result;
}

/// The innermost function, lambda or block whose body holds `offset` of
/// the focus file: what a name written there is looked up from.
const clang::DeclContext* scope_at(CompilationUnit& unit, std::uint32_t offset) {
    auto tree = SelectionTree::create_right(unit, {offset, offset});
    const auto* node = tree.common_ancestor();
    if(!node) {
        return nullptr;
    }
    const auto* scope = &node->decl_context();
    return scope->isFunctionOrMethod() ? scope : nullptr;
}

/// Whether a name the skipped text spells means something only inside
/// the function holding it — a parameter, a local, a member of its class,
/// a template parameter, what a using-directive or -declaration there
/// brings — or something declared past where the text moves to, in
/// `destination`, which it would not see there.
bool names_local(CompilationUnit& unit,
                 const clang::DeclContext* inside,
                 const clang::DeclContext* destination,
                 llvm::StringRef name,
                 clang::SourceLocation moved_to) {
    auto* identifier = &unit.context().Idents.get(name);
    auto found = unqualified_lookup(inside, identifier);
    return found != unqualified_lookup(destination, identifier) ||
           ranges::any_of(found, [&](const clang::Decl* entity) {
               return !unit.before(entity->getLocation(), moved_to);
           });
}

/// The text without the indentation its first line has, from each line
/// that has it, which `indent` replaces.
std::string reindented(llvm::StringRef text, llvm::StringRef old_indent, llvm::StringRef indent) {
    std::string result;
    bool first = true;
    for(auto line: llvm::split(text, '\n')) {
        if(!first) {
            result += '\n';
            if(line.consume_front(old_indent) || !line.trim().empty()) {
                result += indent;
            }
        }
        first = false;
        result += line;
    }
    return result;
}

}  // namespace

void nested_definition(CompilationUnit& unit,
                       LocalSourceRange selection,
                       std::vector<CodeAction>& out) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto& lexical = focus.lexical();
    for(const auto& diagnostic: unit.diagnostics()) {
        if(diagnostic.id.value != clang::diag::err_function_definition_not_allowed ||
           !focus.contains(diagnostic.fid) || !diagnostic.range.valid()) {
            continue;
        }
        auto body = lexical.token_at(diagnostic.range.begin);
        if(body == lexical.tokens.size() ||
           focus.kind(lexical.tokens[body]) != clang::tok::l_brace ||
           lexical.tokens[body].range.begin != diagnostic.range.begin) {
            continue;
        }
        auto skipped = skipped_at(unit, body);
        if(!skipped || !skipped->range.intersects(selection) || !plain_trailing(unit, *skipped)) {
            continue;
        }
        const auto* outer = file_scope_decl_at(unit, skipped->range.begin);
        auto lines = outer ? declaration_lines(unit, outer) : std::nullopt;
        if(!lines || lines->file != focus.file()) {
            continue;
        }

        auto& tokens = lexical.tokens;
        auto name = tokens[skipped->name].text(content);
        auto text = content.slice(skipped->range.begin, skipped->range.end);
        auto old_indent = line_indent(content, skipped->range.begin);
        auto removed = removed_text(content, skipped->range);
        // What the definition names, but its own name; `this` of the
        // enclosing member function among them.
        llvm::SmallVector<llvm::StringRef> names;
        bool names_this = false;
        for(auto index = skipped->first; index < skipped->end; index += 1) {
            names_this |= focus.kind(tokens[index]) == clang::tok::kw_this;
            if(index != skipped->name && focus.kind(tokens[index]) == clang::tok::identifier) {
                names.push_back(tokens[index].text(content));
            }
        }
        const auto* function = outer->getAsFunction();
        auto title_scope =
            function ? std::format(" out of '{}'", display::name_of(function, {.qualified = false}))
                     : "";

        // Out of the function, before the declaration holding it, while it
        // names nothing of its scope, through a macro either, and its own
        // name is free there.
        const auto* inside = scope_at(unit, skipped->range.begin);
        const auto* destination = outer->getLexicalDeclContext();
        auto moved_to = unit.create_location(focus.file(), lines->range.begin);
        auto& context = unit.context();
        auto& pp = unit.sema().getPreprocessor();
        auto local = [&](llvm::StringRef used) {
            return names_local(unit, inside, destination, used, moved_to);
        };
        llvm::DenseMap<const clang::MacroInfo*, bool> expands_to_local;
        // A macro defined past where the text moves to is not one there.
        auto defined_later = [&](llvm::StringRef used) {
            const auto* macro = pp.getMacroInfo(pp.getIdentifierInfo(used));
            return macro && !unit.before(macro->getDefinitionLoc(), moved_to);
        };
        bool names_scope =
            names_this || (inside && ranges::any_of(names, [&](llvm::StringRef used) {
                               return local(used) || defined_later(used) ||
                                      macro_spells(pp, used, local, expands_to_local);
                           }));
        bool movable = inside && !names_scope &&
                       unqualified_lookup(destination, &context.Idents.get(name)).empty();
        if(movable) {
            auto indent = line_indent(content, lines->range.begin);
            auto moved = indent.str() + reindented(text, old_indent, indent) + "\n\n";
            out.push_back(CodeAction{
                .title = std::format("Move '{}'{}", name, title_scope),
                .kind = protocol::CodeActionKind::QuickFix,
                .edits = {{{lines->range.begin, lines->range.begin}, std::move(moved)},
                          {removed, ""}},
            });
        }

        // A lambda capturing the scope it stands in, while its body does not
        // call itself, which a lambda cannot by its own name, through a macro
        // either, and nothing else of its scope takes the name.
        llvm::DenseMap<const clang::MacroInfo*, bool> expands_to_name;
        auto calls_itself = ranges::any_of(names, [&](llvm::StringRef used) {
            return used == name || macro_spells(
                                       pp,
                                       used,
                                       [&](llvm::StringRef word) { return word == name; },
                                       expands_to_name);
        });
        auto* identifier = &context.Idents.get(name);
        auto declared_inside =
            inside && ranges::any_of(inside->decls(), [&](const clang::Decl* decl) {
                const auto* named = llvm::dyn_cast<clang::NamedDecl>(decl);
                return named && named->getIdentifier() == identifier;
            });
        if(!unit.lang_options().CPlusPlus11 || !inside || calls_itself || declared_inside) {
            continue;
        }
        if(auto lambda = as_lambda(unit, *skipped, names_scope)) {
            out.push_back(CodeAction{
                .title = std::format("Turn '{}' into a lambda", name),
                .kind = protocol::CodeActionKind::QuickFix,
                .edits = {{skipped->range, std::move(*lambda)}},
            });
        }
    }
}

}  // namespace clice::feature::action
