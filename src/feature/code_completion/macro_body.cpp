module clice;

import :compile.compilation;
import :feature.code_completion.cursor;
import :feature.code_completion.macro_body;
import :support.text;
import :syntax.lexer;
import :syntax.lexical_scan;
import :syntax.token;
import :vfs.file_system;

namespace clice::feature {

namespace {

enum class EnclosingScope : std::uint8_t {
    Namespace,
    Class,
    Block,
    Enum,
};

bool is_decl_paren_keyword(TokenKind kind, llvm::StringRef spelling) {
    return kind == clang::tok::kw_alignas || kind == clang::tok::kw_decltype ||
           kind == clang::tok::kw_sizeof || kind == clang::tok::kw_noexcept ||
           kind == clang::tok::kw_requires || spelling == "__attribute__" ||
           spelling == "__attribute" || spelling == "__declspec";
}

/// Lexical tracker for the brace scope enclosing a `#define` directive.
struct OpenScopes {
    struct State {
        bool saw_namespace = false;
        bool saw_record = false;
        bool saw_enum = false;
        bool saw_colon = false;
        bool saw_func_params = false;
        bool after_using = false;
        bool after_extern = false;
        bool after_template = false;
        bool prev_decl_paren = false;
        bool prev_can_open_template = false;
        bool after_greater = false;
        bool has_template_template = false;
        std::uint32_t paren_depth = 0;
        std::uint32_t bracket_depth = 0;
        std::uint32_t template_angle_depth = 0;
    };

    struct Frame {
        llvm::SmallVector<EnclosingScope, 8> stack;
        State state;
    };

    explicit OpenScopes(const clang::LangOptions& dialect) :
        dialect(dialect), words(keywords(dialect)) {}

    void reset_decl() {
        auto saved_paren = state.paren_depth;
        state = {};
        state.paren_depth = saved_paren;
    }

    bool in_block() const {
        return ranges::contains(stack, EnclosingScope::Block);
    }

    void read(llvm::StringRef text, std::uint32_t limit) {
        Lexer lexer(text, dialect);
        for(auto token = lexer.advance(); !token.is_eof() && token.range.begin < limit;
            token = lexer.advance()) {
            if(token.is_eod()) {
                continue;
            }
            if(token.is_directive_hash()) {
                auto kw = lexer.advance();
                if(!kw.is_eod() && !kw.is_eof() && kw.is_identifier()) {
                    using enum LexicalInfo::Directive::Kind;
                    auto kw_text = unspliced(kw.text(text));
                    auto kind = directive_kind(kw_text, "");
                    if(kind == If) {
                        bool dead_if = false;
                        if(kw_text == "if") {
                            auto cond = lexer.advance();
                            if(cond.kind == clang::tok::numeric_constant &&
                               cond.text(text) == "0") {
                                auto after_cond = lexer.advance();
                                dead_if = after_cond.is_eod() || after_cond.is_eof();
                                if(!dead_if) {
                                    lexer.advance_until(clang::tok::eod);
                                }
                            } else if(!cond.is_eod() && !cond.is_eof()) {
                                lexer.advance_until(clang::tok::eod);
                            }
                        } else {
                            lexer.advance_until(clang::tok::eod);
                        }
                        if(dead_if) {
                            std::uint32_t nested = 0;
                            for(auto skip = lexer.advance();
                                !skip.is_eof() && skip.range.begin < limit;
                                skip = lexer.advance()) {
                                if(!skip.is_directive_hash()) {
                                    continue;
                                }
                                auto skw = lexer.advance();
                                if(!skw.is_eod() && !skw.is_eof() && skw.is_identifier()) {
                                    auto skind = directive_kind(unspliced(skw.text(text)), "");
                                    if(skind == If) {
                                        nested += 1;
                                    } else if(skind == EndIf) {
                                        if(nested == 0) {
                                            lexer.advance_until(clang::tok::eod);
                                            break;
                                        }
                                        nested -= 1;
                                    } else if(skind == Else && nested == 0) {
                                        if(cond_depth < 64) {
                                            conditionals.push_back({stack, state});
                                        }
                                        cond_depth += 1;
                                        lexer.advance_until(clang::tok::eod);
                                        break;
                                    }
                                }
                                if(!skw.is_eod() && !skw.is_eof()) {
                                    lexer.advance_until(clang::tok::eod);
                                }
                            }
                            continue;
                        }
                        if(cond_depth < 64) {
                            conditionals.push_back({stack, state});
                        }
                        cond_depth += 1;
                        continue;
                    } else if(kind == Else && cond_depth > 0 && cond_depth <= conditionals.size()) {
                        stack = conditionals[cond_depth - 1].stack;
                        state = conditionals[cond_depth - 1].state;
                    } else if(kind == EndIf && cond_depth > 0) {
                        cond_depth -= 1;
                        if(cond_depth < conditionals.size()) {
                            conditionals.pop_back();
                        }
                    }
                }
                if(!kw.is_eod() && !kw.is_eof()) {
                    lexer.advance_until(clang::tok::eod);
                }
                continue;
            }

            if(token.kind == clang::tok::l_brace) {
                EnclosingScope kind = EnclosingScope::Block;
                if(state.saw_enum) {
                    kind = EnclosingScope::Enum;
                } else if(state.saw_record) {
                    kind = EnclosingScope::Class;
                } else if(state.saw_namespace && !in_block()) {
                    kind = EnclosingScope::Namespace;
                }
                stack.push_back(kind);
                state = {};
                continue;
            }
            if(token.kind == clang::tok::r_brace) {
                if(!stack.empty()) {
                    stack.pop_back();
                }
                state = {};
                continue;
            }
            if(token.kind == clang::tok::semi && state.paren_depth == 0) {
                reset_decl();
                continue;
            }

            if(token.kind == clang::tok::l_paren) {
                if(state.paren_depth == 0 && state.template_angle_depth == 0 &&
                   state.bracket_depth == 0 && !state.saw_colon && !state.prev_decl_paren) {
                    state.saw_namespace = false;
                    state.saw_record = false;
                    state.saw_enum = false;
                    state.saw_func_params = true;
                }
                state.paren_depth += 1;
                state.after_using = false;
                state.after_extern = false;
                state.after_template = false;
                state.prev_decl_paren = false;
                state.prev_can_open_template = false;
                state.after_greater = false;
                continue;
            }
            if(token.kind == clang::tok::r_paren) {
                if(state.paren_depth > 0) {
                    state.paren_depth -= 1;
                }
                state.prev_decl_paren = false;
                state.prev_can_open_template = false;
                state.after_greater = false;
                continue;
            }
            if(state.paren_depth > 0) {
                continue;
            }

            if(token.kind == clang::tok::l_square) {
                state.bracket_depth += 1;
                state.prev_decl_paren = false;
                state.prev_can_open_template = false;
                state.after_greater = false;
                continue;
            }
            if(token.kind == clang::tok::r_square) {
                if(state.bracket_depth > 0) {
                    state.bracket_depth -= 1;
                }
                state.prev_decl_paren = false;
                state.prev_can_open_template = false;
                state.after_greater = false;
                continue;
            }

            if(state.after_template && token.kind == clang::tok::less) {
                state.after_template = false;
                state.template_angle_depth = 1;
                state.has_template_template = false;
                state.prev_decl_paren = false;
                state.prev_can_open_template = false;
                state.after_greater = false;
                continue;
            }
            if(state.template_angle_depth > 0) {
                auto tk = lexed_kind(token, text, words);
                // Recover when an unparenthesized comparison (`N < 8`) left
                // `template_angle_depth > 0` past the closing `>` of the
                // template header.
                if(state.after_greater &&
                   (tk == clang::tok::kw_struct || tk == clang::tok::kw_union ||
                    tk == clang::tok::kw_enum ||
                    (tk == clang::tok::kw_class && !state.has_template_template))) {
                    state.template_angle_depth = 0;
                    state.after_greater = false;
                    state.has_template_template = false;
                } else {
                    bool closed = false;
                    if(token.kind == clang::tok::less && state.prev_can_open_template) {
                        state.template_angle_depth += 1;
                    } else if(token.kind == clang::tok::greater) {
                        state.template_angle_depth -= 1;
                        closed = true;
                    } else if(token.kind == clang::tok::greatergreater) {
                        state.template_angle_depth -=
                            std::min<std::uint32_t>(state.template_angle_depth, 2);
                        closed = true;
                    }
                    if(tk == clang::tok::kw_template) {
                        state.has_template_template = true;
                    }
                    state.after_greater = closed;
                    state.prev_can_open_template =
                        tk == clang::tok::identifier || tk == clang::tok::kw_template;
                    state.prev_decl_paren = false;
                    continue;
                }
            }

            if(token.kind == clang::tok::colon && state.bracket_depth == 0 &&
               (state.saw_record || state.saw_enum)) {
                state.saw_colon = true;
                state.prev_decl_paren = false;
                continue;
            }
            if(token.kind == clang::tok::equal) {
                state.saw_namespace = false;
                state.saw_record = false;
                state.saw_enum = false;
                state.after_using = false;
                state.after_extern = false;
                state.after_template = false;
                state.prev_decl_paren = false;
                continue;
            }

            if(state.after_extern) {
                state.after_extern = false;
                if(clang::tok::isStringLiteral(token.kind)) {
                    state.saw_namespace = true;
                    state.prev_decl_paren = false;
                    continue;
                }
            }

            auto kind = lexed_kind(token, text, words);
            auto spelling = token.is_identifier() ? unspliced(token.text(text)) : std::string();
            state.prev_decl_paren = is_decl_paren_keyword(kind, spelling);

            if(kind == clang::tok::kw_using) {
                state.after_using = true;
                state.after_template = false;
                continue;
            }
            if(kind == clang::tok::kw_namespace) {
                if(!state.after_using) {
                    state.saw_namespace = true;
                }
                state.after_using = false;
                continue;
            }
            state.after_using = false;

            if(kind == clang::tok::kw_extern) {
                state.after_extern = true;
                continue;
            }
            if(kind == clang::tok::kw_export && !in_block() && !state.saw_func_params) {
                state.saw_namespace = true;
                continue;
            }
            if(kind == clang::tok::kw_template) {
                state.after_template = true;
                continue;
            }
            state.after_template = false;

            if(state.saw_func_params || state.bracket_depth > 0 || state.saw_colon) {
                continue;
            }
            if(kind == clang::tok::kw_enum) {
                state.saw_enum = true;
            } else if((kind == clang::tok::kw_class || kind == clang::tok::kw_struct ||
                       kind == clang::tok::kw_union) &&
                      !state.saw_enum) {
                state.saw_record = true;
            }
        }
    }

    EnclosingScope current() const {
        return stack.empty() ? EnclosingScope::Namespace : stack.back();
    }

    const clang::LangOptions& dialect;
    const clang::IdentifierTable& words;
    llvm::SmallVector<EnclosingScope, 8> stack;
    llvm::SmallVector<Frame, 4> conditionals;
    State state;
    std::uint32_t cond_depth = 0;
};

EnclosingScope enclosing_scope(const CompilationInput& input,
                               llvm::StringRef text,
                               std::uint32_t define_begin,
                               const clang::LangOptions& dialect) {
    OpenScopes scopes(dialect);
    for(const auto& path: input.forced_includes) {
        if(auto it = input.buffers.find(path); it != input.buffers.end()) {
            auto buf = vfs::without_bom(it->second);
            scopes.read(buf, static_cast<std::uint32_t>(buf.size()));
        }
    }
    scopes.read(text, define_begin);
    return scopes.current();
}

bool has_identifier(llvm::StringRef text,
                    llvm::StringRef name,
                    const clang::LangOptions& dialect,
                    LocalSourceRange skip = {}) {
    Lexer lexer(text, dialect);
    for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
        if(skip.length() > 0 && token.range.begin >= skip.begin && token.range.end <= skip.end) {
            continue;
        }
        if(token.is_identifier() && unspliced(token.text(text)) == name) {
            return true;
        }
    }
    return false;
}

bool is_pasteable(const Token& token) {
    return token.is_identifier() || token.kind == clang::tok::numeric_constant;
}

struct BodyEdit {
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
    llvm::StringLiteral replacement;
};

/// Sanitize preprocessor-only operators inside `body` (`#param`, `##`,
/// `__VA_OPT__(...)`, stray `\`) and return the sanitized text along with
/// verbatim copy runs relative to `body`.
std::pair<std::string, std::vector<SyntheticRun>>
    sanitize_body(llvm::StringRef body,
                  const MacroBody& macro,
                  const clang::LangOptions& dialect,
                  llvm::SmallVectorImpl<Token>& code_tokens) {
    Lexer lexer(body, dialect, {.keep_comments = true});
    for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
        if(!token.is_eod() && token.kind != clang::tok::comment) {
            code_tokens.push_back(token);
        }
    }

    auto next_code = [&](std::size_t idx) -> std::optional<std::size_t> {
        return idx + 1 < code_tokens.size() ? std::optional(idx + 1) : std::nullopt;
    };

    // Pre-match parentheses in one linear pass so unmatched `__VA_OPT__(`
    // openers never scan quadratically.
    std::vector<std::optional<std::size_t>> matching_rparen(code_tokens.size());
    llvm::SmallVector<std::size_t, 16> open_parens;
    for(std::size_t i = 0; i < code_tokens.size(); i += 1) {
        if(code_tokens[i].kind == clang::tok::l_paren) {
            open_parens.push_back(i);
        } else if(code_tokens[i].kind == clang::tok::r_paren && !open_parens.empty()) {
            matching_rparen[open_parens.back()] = i;
            open_parens.pop_back();
        }
    }

    std::vector<BodyEdit> edits;
    llvm::SmallVector<bool, 32> consumed(code_tokens.size(), false);

    for(std::size_t i = 0; i < code_tokens.size(); i += 1) {
        if(consumed[i]) {
            continue;
        }
        const auto& tok = code_tokens[i];

        // Stray backslash not forming a line splice (e.g. half-typed `\` at
        // the cursor).
        if(tok.kind == clang::tok::unknown && tok.text(body) == "\\") {
            edits.push_back({tok.range.begin, tok.range.end, " "});
            continue;
        }

        // Stringification `#param` -> `""` in function-like macros, except for
        // the active `#param|` at the cursor which replaces `#` with ` + ` so
        // Clang parses the prefix even after a string literal (`"err: " #fi|`).
        if(tok.kind == clang::tok::hash) {
            if(macro.function_like) {
                auto next = next_code(i);
                if(next && code_tokens[*next].is_identifier()) {
                    bool at_cursor =
                        macro.stringizing && code_tokens[*next].range.end == body.size();
                    if(at_cursor) {
                        edits.push_back({tok.range.begin, tok.range.end, " + "});
                        continue;
                    }
                    edits.push_back({tok.range.begin, code_tokens[*next].range.end, R"("")"});
                    consumed[*next] = true;
                    continue;
                }
                if(macro.stringizing && !next) {
                    edits.push_back({tok.range.begin, tok.range.end, " + "});
                    continue;
                }
            }
            edits.push_back({tok.range.begin, tok.range.end, " "});
            continue;
        }

        // Token pasting `##`: `, ## __VA_ARGS__` drops `##`, `a ## b` glues
        // completed identifiers/numbers before the cursor (never gluing the
        // partial token at the cursor, which would corrupt edits), and other
        // `##` become spaces.
        if(tok.kind == clang::tok::hashhash) {
            bool has_prev = i > 0 && !consumed[i - 1];
            auto next = next_code(i);
            if(has_prev && code_tokens[i - 1].kind == clang::tok::comma) {
                edits.push_back({tok.range.begin, tok.range.end, " "});
            } else if(has_prev && next && is_pasteable(code_tokens[i - 1]) &&
                      is_pasteable(code_tokens[*next]) &&
                      code_tokens[*next].range.end < body.size()) {
                edits.push_back({code_tokens[i - 1].range.end, code_tokens[*next].range.begin, ""});
            } else {
                edits.push_back({tok.range.begin, tok.range.end, " "});
            }
            continue;
        }

        // C++20/C23 `__VA_OPT__(...)`: unwrap the outer call so the inner
        // expression parses normally.
        if(tok.is_identifier() && unspliced(tok.text(body)) == "__VA_OPT__") {
            if(auto lparen = next_code(i);
               lparen && code_tokens[*lparen].kind == clang::tok::l_paren) {
                edits.push_back({tok.range.begin, code_tokens[*lparen].range.end, " "});
                consumed[*lparen] = true;
                if(auto rparen = matching_rparen[*lparen]) {
                    edits.push_back(
                        {code_tokens[*rparen].range.begin, code_tokens[*rparen].range.end, " "});
                    consumed[*rparen] = true;
                }
            }
        }
    }

    ranges::sort(edits, {}, &BodyEdit::begin);

    std::string out;
    out.reserve(body.size() + 8);
    std::vector<SyntheticRun> runs;
    std::uint32_t pos = 0;
    for(const auto& edit: edits) {
        if(edit.begin < pos) {
            continue;
        }
        if(edit.begin > pos) {
            runs.push_back({
                .synthetic_begin = static_cast<std::uint32_t>(out.size()),
                .original_begin = pos,
                .length = edit.begin - pos,
            });
            out += body.slice(pos, edit.begin);
        }
        out += edit.replacement;
        pos = edit.end;
    }
    if(pos < body.size()) {
        runs.push_back({
            .synthetic_begin = static_cast<std::uint32_t>(out.size()),
            .original_begin = pos,
            .length = static_cast<std::uint32_t>(body.size()) - pos,
        });
        out += body.drop_front(pos);
    }
    return {std::move(out), std::move(runs)};
}

bool is_statement_keyword(TokenKind kind) {
    switch(kind) {
        case clang::tok::kw_if:
        case clang::tok::kw_else:
        case clang::tok::kw_for:
        case clang::tok::kw_while:
        case clang::tok::kw_do:
        case clang::tok::kw_switch:
        case clang::tok::kw_try:
        case clang::tok::kw_catch:
        case clang::tok::kw_return:
        case clang::tok::kw_break:
        case clang::tok::kw_continue:
        case clang::tok::kw_goto:
        case clang::tok::kw_throw:
        case clang::tok::kw_co_return:
        case clang::tok::kw_co_yield: return true;
        default: return false;
    }
}

/// Whether a macro body written at namespace or class scope is itself a
/// top-level declaration (`namespace ...`, `extern "C" ...`, or a function
/// definition `... name(...) [qualifiers / -> ret] { ...`) that must be
/// emitted bare rather than wrapped inside `void __clice_macro() { ... }`.
bool is_bare_top_level(EnclosingScope scope,
                       llvm::StringRef body,
                       llvm::ArrayRef<Token> tokens,
                       const clang::IdentifierTable& words) {
    if(tokens.empty()) {
        return false;
    }
    if(scope == EnclosingScope::Namespace || scope == EnclosingScope::Class) {
        std::size_t head = 0;
        while(head < tokens.size()) {
            auto k = lexed_kind(tokens[head], body, words);
            if(k == clang::tok::kw_inline || k == clang::tok::kw_export) {
                head += 1;
                continue;
            }
            if(k == clang::tok::kw_template ||
               (scope == EnclosingScope::Namespace && k == clang::tok::kw_namespace)) {
                return true;
            }
            if(scope == EnclosingScope::Namespace && k == clang::tok::kw_extern &&
               head + 1 < tokens.size() && clang::tok::isStringLiteral(tokens[head + 1].kind)) {
                return true;
            }
            break;
        }
    }

    std::uint32_t brace_depth = 0;
    std::size_t stmt_start = 0;
    for(std::size_t i = 0; i < tokens.size(); i += 1) {
        auto k = tokens[i].kind;
        if(k == clang::tok::semi && brace_depth == 0) {
            stmt_start = i + 1;
            continue;
        }
        if(k == clang::tok::r_brace && brace_depth > 0) {
            brace_depth -= 1;
            continue;
        }
        if(k != clang::tok::l_brace) {
            continue;
        }
        if(brace_depth > 0) {
            brace_depth += 1;
            continue;
        }
        if(stmt_start < i && is_statement_keyword(lexed_kind(tokens[stmt_start], body, words))) {
            brace_depth += 1;
            continue;
        }

        // Find the first function-declarator `(...)` in `[stmt_start, i)`.
        std::uint32_t pdepth = 0;
        std::uint32_t bdepth = 0;
        bool saw_equal = false;
        std::optional<std::size_t> operator_pos;
        std::optional<std::size_t> open_paren;
        std::optional<std::size_t> close_paren;
        for(std::size_t j = stmt_start; j < i; j += 1) {
            auto tk = tokens[j].kind;
            if(pdepth == 0 && bdepth == 0 && !operator_pos &&
               lexed_kind(tokens[j], body, words) == clang::tok::kw_operator) {
                operator_pos = j;
                continue;
            }
            if(tk == clang::tok::l_square) {
                bdepth += 1;
                continue;
            }
            if(tk == clang::tok::r_square) {
                if(bdepth > 0) {
                    bdepth -= 1;
                }
                continue;
            }
            if(tk == clang::tok::equal && pdepth == 0 && bdepth == 0 && !operator_pos) {
                saw_equal = true;
                break;
            }
            if(tk == clang::tok::l_paren) {
                if(pdepth == 0 && bdepth == 0 && !open_paren && j > stmt_start) {
                    if(operator_pos) {
                        // For `operator()(...)`, skip the `()` forming the
                        // operator name itself and capture the parameter list.
                        if(j > *operator_pos + 1) {
                            open_paren = j;
                        }
                    } else {
                        auto prev_kind = lexed_kind(tokens[j - 1], body, words);
                        auto prev_text = tokens[j - 1].is_identifier()
                                             ? unspliced(tokens[j - 1].text(body))
                                             : std::string();
                        bool has_return_or_qual =
                            j - 1 > stmt_start ||
                            (scope == EnclosingScope::Class && prev_kind == clang::tok::identifier);
                        if(has_return_or_qual && !is_decl_paren_keyword(prev_kind, prev_text) &&
                           prev_kind == clang::tok::identifier) {
                            open_paren = j;
                        }
                    }
                }
                pdepth += 1;
            } else if(tk == clang::tok::r_paren && pdepth > 0) {
                pdepth -= 1;
                if(pdepth == 0 && open_paren && !close_paren) {
                    close_paren = j;
                    break;
                }
            }
        }

        if(!saw_equal && open_paren && close_paren) {
            // Confirm only function qualifiers, trailing return (`-> ...`), or
            // ctor initializer (`: ...`) lie between `)` and `{`.
            bool valid_trailer = true;
            std::uint32_t tdepth = 0;
            for(std::size_t j = *close_paren + 1; j < i; j += 1) {
                auto tk = lexed_kind(tokens[j], body, words);
                if(tk == clang::tok::arrow || tk == clang::tok::colon) {
                    break;
                }
                if(tk == clang::tok::l_paren) {
                    tdepth += 1;
                    continue;
                }
                if(tk == clang::tok::r_paren) {
                    if(tdepth == 0) {
                        valid_trailer = false;
                        break;
                    }
                    tdepth -= 1;
                    continue;
                }
                if(tdepth > 0) {
                    continue;
                }
                if(tk == clang::tok::kw_const || tk == clang::tok::kw_volatile ||
                   tk == clang::tok::kw_noexcept || tk == clang::tok::kw_throw ||
                   tk == clang::tok::amp || tk == clang::tok::ampamp) {
                    continue;
                }
                if(tokens[j].is_identifier()) {
                    auto word = unspliced(tokens[j].text(body));
                    if(word == "override" || word == "final") {
                        continue;
                    }
                }
                valid_trailer = false;
                break;
            }
            if(valid_trailer) {
                return true;
            }
        }
        brace_depth += 1;
    }
    return false;
}

}  // namespace

std::optional<LocalSourceRange> SynthesizedMacro::map_range(LocalSourceRange range) const {
    if(range.end <= directive_begin) {
        return range;
    }
    for(const auto& run: runs) {
        if(run.synthetic_begin <= range.begin && range.end <= run.synthetic_begin + run.length) {
            auto delta = range.begin - run.synthetic_begin;
            return LocalSourceRange(run.original_begin + delta,
                                    run.original_begin + delta + range.length());
        }
    }
    return std::nullopt;
}

bool SynthesizedMacro::is_internal_decl(const clang::NamedDecl* decl, CompilationUnit& unit) const {
    if(!decl || decl->getLocation().isInvalid()) {
        return false;
    }
    auto at = unit.written_at(decl->getLocation());
    if(at.file != unit.focus_file().file() || at.offset < prologue.begin ||
       at.offset >= prologue.end) {
        return false;
    }
    auto* id = decl->getIdentifier();
    return !id || decl->isImplicit() || id->getName() == "__clice_macro";
}

bool macro_referenced_elsewhere(llvm::StringRef text,
                                const MacroBody& macro,
                                const CompilationInput& input,
                                const clang::LangOptions& dialect) {
    if(has_identifier(text, macro.name, dialect, {macro.directive_begin, macro.directive_end})) {
        return true;
    }
    if(!input.suffix.empty()) {
        if(auto it = input.buffers.find(input.suffix); it != input.buffers.end()) {
            auto buf = vfs::without_bom(it->second);
            if(has_identifier(buf, macro.name, dialect)) {
                return true;
            }
        }
    }
    return false;
}

std::optional<SynthesizedMacro> synthesize_macro_body(const CompilationInput& input,
                                                      llvm::StringRef raw_bytes,
                                                      std::uint32_t offset,
                                                      const MacroBody& macro,
                                                      const clang::LangOptions& dialect) {
    auto bom = vfs::bom_length(raw_bytes);
    auto text = raw_bytes.drop_front(bom);
    assert(offset >= macro.body_begin && offset <= text.size());

    auto scope = enclosing_scope(input, text, macro.directive_begin, dialect);
    if(scope == EnclosingScope::Enum || (scope == EnclosingScope::Class && !dialect.CPlusPlus)) {
        // LIMITATION: macro bodies inside an enum (or a C struct/union) cannot
        // be wrapped in a synthetic function or block.
        return std::nullopt;
    }

    std::string body_slice = text.slice(macro.body_begin, offset).str();
    llvm::SmallVector<Token, 32> body_tokens;
    auto [sanitized, runs] = sanitize_body(body_slice, macro, dialect, body_tokens);

    llvm::StringRef prefix_code;
    std::string suffix_code;
    if(scope == EnclosingScope::Block) {
        prefix_code = "{ ";
        suffix_code = " }";
    } else if(!is_bare_top_level(scope, body_slice, body_tokens, keywords(dialect))) {
        prefix_code = "void __clice_macro() { ";
        suffix_code = " }";
    }

    // Inside a C++ class, keep the remainder of the class body so members
    // declared after the macro stay visible to complete-class lookup.
    llvm::StringRef class_tail;
    if(scope == EnclosingScope::Class && macro.directive_end < text.size()) {
        std::uint32_t open_parens = 0;
        std::uint32_t open_braces = 0;
        for(const auto& tok: body_tokens) {
            if(tok.kind == clang::tok::l_paren) {
                open_parens += 1;
            } else if(tok.kind == clang::tok::r_paren && open_parens > 0) {
                open_parens -= 1;
            } else if(tok.kind == clang::tok::l_brace) {
                open_braces += 1;
            } else if(tok.kind == clang::tok::r_brace && open_braces > 0) {
                open_braces -= 1;
            }
        }
        auto rest = text.substr(macro.directive_end);
        Lexer lexer(rest, dialect);
        std::uint32_t depth = 1;
        std::uint32_t end = 0;
        for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
            if(token.is_directive_hash()) {
                lexer.advance_until(clang::tok::eod);
                continue;
            }
            if(token.kind == clang::tok::l_brace) {
                depth += 1;
            } else if(token.kind == clang::tok::r_brace) {
                depth -= 1;
                if(depth == 0) {
                    end = token.range.end;
                    break;
                }
            }
        }
        if(end > 0) {
            std::string closers;
            closers.append(open_parens, ')');
            closers.append(open_braces, '}');
            suffix_code = closers + suffix_code + "\n";
            class_tail = rest.take_front(end);
        }
    }

    auto body_synth_begin = macro.directive_begin + static_cast<std::uint32_t>(prefix_code.size());
    for(auto& run: runs) {
        run.synthetic_begin += body_synth_begin;
        run.original_begin += macro.body_begin;
    }

    SynthesizedMacro result{
        .offset = body_synth_begin + static_cast<std::uint32_t>(sanitized.size()),
        .prologue = {macro.directive_begin, body_synth_begin},
        .runs = std::move(runs),
        .directive_begin = macro.directive_begin,
    };

    result.bytes.reserve(bom + macro.directive_begin + prefix_code.size() + sanitized.size() +
                         suffix_code.size() + class_tail.size() + (class_tail.empty() ? 0 : 1));
    result.bytes.append(raw_bytes.take_front(bom + macro.directive_begin));
    result.bytes.append(prefix_code);
    result.bytes.append(sanitized);
    result.bytes.append(suffix_code);
    if(!class_tail.empty()) {
        result.bytes.append(class_tail);
        result.bytes.push_back(';');
    }
    return result;
}

}  // namespace clice::feature
