module clice;

import :compile.compilation;
import :feature.code_completion.cursor;
import :feature.code_completion.macro_body;
import :feature.code_completion;
import :support.fuzzy_matcher;
import :support.text;
import :syntax.lexer;
import :syntax.lexical_scan;
import :syntax.position;
import :syntax.token;
import :vfs.file_system;

namespace clice::feature {

namespace {

enum class EnclosingScope : std::uint8_t {
    Namespace,
    ExternC,
    Class,
    LocalClass,
    Block,
    Enum,
};

struct OpenScopes {
    explicit OpenScopes(const clang::LangOptions& dialect) :
        dialect(dialect), words(keywords(dialect)) {}

    void reset_decl() {
        saw_namespace = false;
        saw_extern_c = false;
        saw_record = false;
        saw_enum = false;
        after_using = false;
        after_extern = false;
        after_template = false;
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
                    auto kind = directive_kind(unspliced(kw.text(text)), "");
                    if(kind == If) {
                        if(cond_depth < 64) {
                            conditionals.push_back(stack);
                        }
                        cond_depth += 1;
                    } else if(kind == Else && cond_depth > 0 && cond_depth <= conditionals.size()) {
                        stack = conditionals[cond_depth - 1];
                        reset_decl();
                        paren_depth = 0;
                        template_angle_depth = 0;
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

            if(token.kind == clang::tok::l_paren) {
                if(paren_depth == 0 && template_angle_depth == 0) {
                    saw_record = false;
                    saw_enum = false;
                }
                paren_depth += 1;
                after_using = false;
                after_extern = false;
                after_template = false;
                continue;
            }
            if(token.kind == clang::tok::r_paren) {
                if(paren_depth > 0) {
                    paren_depth -= 1;
                }
                if(paren_depth == 0 && template_angle_depth == 0) {
                    saw_record = false;
                    saw_enum = false;
                }
                continue;
            }

            if(after_template && token.kind == clang::tok::less) {
                after_template = false;
                template_angle_depth = 1;
                continue;
            }
            if(template_angle_depth > 0) {
                if(paren_depth == 0) {
                    if(token.kind == clang::tok::less) {
                        template_angle_depth += 1;
                    } else if(token.kind == clang::tok::greater) {
                        template_angle_depth -= 1;
                    } else if(token.kind == clang::tok::greatergreater) {
                        template_angle_depth -= std::min<std::uint32_t>(template_angle_depth, 2);
                    }
                }
                continue;
            }

            if(token.kind == clang::tok::l_brace) {
                EnclosingScope kind = EnclosingScope::Block;
                if(saw_enum) {
                    kind = EnclosingScope::Enum;
                } else if(saw_record) {
                    kind = in_block() ? EnclosingScope::LocalClass : EnclosingScope::Class;
                } else if(!in_block()) {
                    if(saw_namespace) {
                        kind = EnclosingScope::Namespace;
                    } else if(saw_extern_c) {
                        kind = EnclosingScope::ExternC;
                    }
                }
                stack.push_back(kind);
                reset_decl();
                paren_depth = 0;
                continue;
            }
            if(token.kind == clang::tok::r_brace) {
                if(!stack.empty()) {
                    stack.pop_back();
                }
                reset_decl();
                paren_depth = 0;
                continue;
            }
            if(token.kind == clang::tok::semi && paren_depth == 0) {
                reset_decl();
                continue;
            }
            if(paren_depth > 0) {
                continue;
            }

            if(token.kind == clang::tok::equal) {
                saw_record = false;
                saw_enum = false;
                after_using = false;
                after_extern = false;
                after_template = false;
                continue;
            }

            if(after_extern) {
                after_extern = false;
                if(token.kind == clang::tok::string_literal && token.text(text) == R"("C")") {
                    saw_extern_c = true;
                    continue;
                }
            }

            auto kind = lexed_kind(token, text, words);
            if(kind == clang::tok::kw_using) {
                after_using = true;
                after_template = false;
                continue;
            }
            if(kind == clang::tok::kw_namespace) {
                if(!after_using) {
                    saw_namespace = true;
                }
                after_using = false;
                continue;
            }
            after_using = false;

            if(kind == clang::tok::kw_extern) {
                after_extern = true;
                continue;
            }
            if(kind == clang::tok::kw_template) {
                after_template = true;
                continue;
            }
            after_template = false;

            if(kind == clang::tok::kw_enum) {
                saw_enum = true;
            } else if((kind == clang::tok::kw_class || kind == clang::tok::kw_struct ||
                       kind == clang::tok::kw_union) &&
                      !saw_enum) {
                saw_record = true;
            }
        }
    }

    EnclosingScope current() const {
        return stack.empty() ? EnclosingScope::Namespace : stack.back();
    }

    const clang::LangOptions& dialect;

    const clang::IdentifierTable& words;

    llvm::SmallVector<EnclosingScope, 8> stack;

    llvm::SmallVector<llvm::SmallVector<EnclosingScope, 8>, 4> conditionals;

    bool saw_namespace = false;

    bool saw_extern_c = false;

    bool saw_record = false;

    bool saw_enum = false;

    bool after_using = false;

    bool after_extern = false;

    bool after_template = false;

    std::uint32_t paren_depth = 0;

    std::uint32_t template_angle_depth = 0;

    std::uint32_t cond_depth = 0;
};

EnclosingScope enclosing_scope(const CompilationInput& input,
                               llvm::StringRef text,
                               std::uint32_t define_begin,
                               const clang::LangOptions& dialect) {
    OpenScopes scopes(dialect);
    for(const auto& path: input.forced_includes) {
        if(auto it = input.buffers.find(path); it != input.buffers.end()) {
            llvm::StringRef buf = it->second;
            buf = buf.drop_front(vfs::bom_length(buf));
            scopes.read(buf, static_cast<std::uint32_t>(buf.size()));
        }
    }
    scopes.read(text, define_begin);
    return scopes.current();
}

/// Whether `text` (from `start` onward) references `macro_name` as an
/// identifier before an `#undef` or redefinition of the same macro.
bool text_invokes_macro(llvm::StringRef text,
                        std::uint32_t start,
                        llvm::StringRef macro_name,
                        const clang::LangOptions& dialect,
                        bool& redefined_or_undef) {
    auto rest = text.substr(start);
    Lexer lexer(rest, dialect);
    for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
        if(token.is_eod()) {
            continue;
        }
        if(token.is_directive_hash()) {
            auto kw = lexer.advance();
            if(kw.is_eod() || kw.is_eof()) {
                continue;
            }
            if(kw.is_identifier()) {
                auto directive = unspliced(kw.text(rest));
                if(directive == "undef" || directive == "define") {
                    auto name = lexer.advance();
                    if(!name.is_eod() && !name.is_eof() && name.is_identifier() &&
                       unspliced(name.text(rest)) == macro_name) {
                        redefined_or_undef = true;
                        return false;
                    }
                    // For `#define OTHER ...`, scan its body too: another
                    // macro may expand `macro_name` when invoked later.
                    if(directive == "define") {
                        continue;
                    }
                }
            }
            continue;
        }
        if(token.is_identifier() && unspliced(token.text(rest)) == macro_name) {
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
/// verbatim copy runs relative to `body` (caller shifts by offsets).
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

        // Stringification `#param` -> `""` in function-like macros; stray `#`
        // -> `" "`.
        if(tok.kind == clang::tok::hash) {
            if(macro.function_like) {
                if(auto next = next_code(i); next && code_tokens[*next].is_identifier()) {
                    edits.push_back({tok.range.begin, code_tokens[*next].range.end, R"("")"});
                    consumed[*next] = true;
                    continue;
                }
            }
            edits.push_back({tok.range.begin, tok.range.end, " "});
            continue;
        }

        // Token pasting `##`: `, ## __VA_ARGS__` drops `##`, `a ## b` glues
        // adjacent identifiers/numbers, and trailing `##` becomes a space.
        if(tok.kind == clang::tok::hashhash) {
            bool has_prev = i > 0 && !consumed[i - 1];
            auto next = next_code(i);
            if(has_prev && code_tokens[i - 1].kind == clang::tok::comma) {
                edits.push_back({tok.range.begin, tok.range.end, " "});
            } else if(has_prev && next && is_pasteable(code_tokens[i - 1]) &&
                      is_pasteable(code_tokens[*next])) {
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
                std::uint32_t depth = 1;
                for(std::size_t j = *lparen + 1; j < code_tokens.size(); j += 1) {
                    if(code_tokens[j].kind == clang::tok::l_paren) {
                        depth += 1;
                    } else if(code_tokens[j].kind == clang::tok::r_paren) {
                        depth -= 1;
                        if(depth == 0) {
                            edits.push_back(
                                {code_tokens[j].range.begin, code_tokens[j].range.end, " "});
                            consumed[j] = true;
                            break;
                        }
                    }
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

/// Heuristic: whether macro parameter `param` is clearly used as a type name
/// in `tokens` (e.g. `std::vector<T>`, `static_cast<T>`, `T::`, `new T`,
/// `using X = T`, `typedef T X`).
bool param_used_as_type(llvm::StringRef param,
                        llvm::StringRef body,
                        llvm::ArrayRef<Token> tokens,
                        const clang::IdentifierTable& words) {
    auto is_cast_kw = [](TokenKind kind) {
        return kind == clang::tok::kw_static_cast || kind == clang::tok::kw_reinterpret_cast ||
               kind == clang::tok::kw_dynamic_cast || kind == clang::tok::kw_const_cast;
    };
    auto is_type_arg_terminator = [](TokenKind kind) {
        return kind == clang::tok::greater || kind == clang::tok::greatergreater ||
               kind == clang::tok::comma || kind == clang::tok::ellipsis;
    };

    for(std::size_t i = 0; i < tokens.size(); i += 1) {
        if(!tokens[i].is_identifier() || unspliced(tokens[i].text(body)) != param) {
            continue;
        }
        // `P::`
        if(i + 1 < tokens.size() && tokens[i + 1].kind == clang::tok::coloncolon) {
            return true;
        }
        // `new P`, `typedef P ...`, or `using X = P`
        if(i > 0) {
            auto prev = lexed_kind(tokens[i - 1], body, words);
            if(prev == clang::tok::kw_new || prev == clang::tok::kw_typedef) {
                return true;
            }
            if(tokens[i - 1].kind == clang::tok::equal && i >= 3 &&
               lexed_kind(tokens[i - 3], body, words) == clang::tok::kw_using) {
                return true;
            }
        }
        // Inside `< ... P ... >` of a template-id or C++ cast.
        if(i > 0 && i + 1 < tokens.size()) {
            auto prev = lexed_kind(tokens[i - 1], body, words);
            auto next = lexed_kind(tokens[i + 1], body, words);
            bool valid_prev = prev == clang::tok::less || prev == clang::tok::comma ||
                              prev == clang::tok::kw_const || prev == clang::tok::kw_volatile ||
                              prev == clang::tok::kw_typename || prev == clang::tok::kw_class ||
                              prev == clang::tok::kw_struct;
            bool valid_next = is_type_arg_terminator(next) || next == clang::tok::star ||
                              next == clang::tok::amp || next == clang::tok::kw_const ||
                              next == clang::tok::kw_volatile || next == clang::tok::l_square ||
                              (next == clang::tok::ampamp && i + 2 < tokens.size() &&
                               is_type_arg_terminator(tokens[i + 2].kind));
            if(!valid_prev || !valid_next) {
                continue;
            }
            std::optional<std::size_t> open_angle;
            std::uint32_t depth = 0;
            for(std::size_t j = i; j > 0; j -= 1) {
                auto k = tokens[j - 1].kind;
                if(k == clang::tok::semi || k == clang::tok::l_brace || k == clang::tok::r_brace) {
                    break;
                }
                if(k == clang::tok::greater) {
                    depth += 1;
                } else if(k == clang::tok::less) {
                    if(depth == 0) {
                        open_angle = j - 1;
                        break;
                    }
                    depth -= 1;
                }
            }
            if(open_angle && *open_angle > 0) {
                auto before_angle = lexed_kind(tokens[*open_angle - 1], body, words);
                bool cast_or_template =
                    is_cast_kw(before_angle) || before_angle == clang::tok::identifier;
                if(cast_or_template) {
                    std::uint32_t adepth = 1;
                    bool invalid_op = false;
                    for(std::size_t j = *open_angle + 1; j < tokens.size(); j += 1) {
                        auto k = tokens[j].kind;
                        if(k == clang::tok::semi || k == clang::tok::l_brace ||
                           k == clang::tok::r_brace || k == clang::tok::pipepipe ||
                           k == clang::tok::equalequal || k == clang::tok::exclaimequal ||
                           k == clang::tok::lessequal || k == clang::tok::greaterequal ||
                           k == clang::tok::equal || k == clang::tok::question) {
                            invalid_op = true;
                            break;
                        }
                        if(k == clang::tok::ampamp &&
                           !(j + 1 < tokens.size() && is_type_arg_terminator(tokens[j + 1].kind))) {
                            invalid_op = true;
                            break;
                        }
                        if(k == clang::tok::less) {
                            adepth += 1;
                        } else if(k == clang::tok::greater) {
                            adepth -= 1;
                            if(adepth == 0) {
                                return true;
                            }
                        } else if(k == clang::tok::greatergreater) {
                            adepth -= std::min<std::uint32_t>(adepth, 2);
                            if(adepth == 0) {
                                return true;
                            }
                        }
                    }
                    if(invalid_op) {
                        continue;
                    }
                }
            }
        }
    }
    return false;
}

enum class BodyForm : std::uint8_t {
    Statements,
    TopLevelNamespace,
    TopLevelFunctionDef,
};

/// Classify macro bodies written at namespace scope that cannot live inside a
/// synthetic function body (`namespace foo { ...` or `int foo() { ...`).
BodyForm classify_top_level_body(llvm::StringRef body,
                                 llvm::ArrayRef<Token> tokens,
                                 const clang::IdentifierTable& words) {
    if(tokens.empty()) {
        return BodyForm::Statements;
    }
    if(lexed_kind(tokens.front(), body, words) == clang::tok::kw_namespace) {
        return BodyForm::TopLevelNamespace;
    }

    // Look for a top-level `{` immediately following a function declarator
    // `... name(...) [qualifiers/trailing-return] {` (excluding control flow
    // statements and lambdas).
    std::uint32_t brace_depth = 0;
    std::uint32_t stmt_start = 0;
    for(std::size_t i = 0; i < tokens.size(); i += 1) {
        auto k = tokens[i].kind;
        if(k == clang::tok::semi && brace_depth == 0) {
            stmt_start = static_cast<std::uint32_t>(i + 1);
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
        // Walk backwards from `{` over optional trailing qualifiers to find `)`.
        std::size_t j = i;
        while(j > stmt_start) {
            auto prev_kind = lexed_kind(tokens[j - 1], body, words);
            if(prev_kind == clang::tok::kw_const || prev_kind == clang::tok::kw_volatile ||
               prev_kind == clang::tok::kw_noexcept || prev_kind == clang::tok::amp ||
               prev_kind == clang::tok::ampamp) {
                j -= 1;
                continue;
            }
            if(tokens[j - 1].is_identifier()) {
                auto text = unspliced(tokens[j - 1].text(body));
                if(text == "override" || text == "final") {
                    j -= 1;
                    continue;
                }
            }
            break;
        }
        if(j > stmt_start && tokens[j - 1].kind == clang::tok::r_paren) {
            // Find matching `(`.
            std::uint32_t pdepth = 1;
            std::size_t open = j - 1;
            while(open > stmt_start && pdepth > 0) {
                open -= 1;
                if(tokens[open].kind == clang::tok::r_paren) {
                    pdepth += 1;
                } else if(tokens[open].kind == clang::tok::l_paren) {
                    pdepth -= 1;
                }
            }
            if(pdepth == 0 && open > stmt_start) {
                auto callee = lexed_kind(tokens[open - 1], body, words);
                bool control_or_lambda =
                    callee == clang::tok::kw_if || callee == clang::tok::kw_for ||
                    callee == clang::tok::kw_while || callee == clang::tok::kw_switch ||
                    callee == clang::tok::kw_catch || callee == clang::tok::r_square;
                // Require at least a return type / specifier before the name.
                if(!control_or_lambda && callee == clang::tok::identifier &&
                   open - 1 > stmt_start) {
                    return BodyForm::TopLevelFunctionDef;
                }
            }
        }
        brace_depth += 1;
    }
    return BodyForm::Statements;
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
    if(!id) {
        return true;
    }
    auto name = id->getName();
    return decl->isImplicit() || name == "__clice_macro" || name.starts_with("__clice_T");
}

bool SynthesizedMacro::is_macro_param(const clang::NamedDecl* decl, CompilationUnit& unit) const {
    if(!decl || decl->getLocation().isInvalid() || is_internal_decl(decl, unit)) {
        return false;
    }
    auto at = unit.written_at(decl->getLocation());
    return at.file == unit.focus_file().file() && prologue.begin <= at.offset &&
           at.offset < prologue.end;
}

bool macro_invoked_after(llvm::StringRef text,
                         const MacroBody& macro,
                         const CompilationInput& input,
                         const clang::LangOptions& dialect) {
    bool stopped = false;
    if(text_invokes_macro(text, macro.directive_end, macro.name, dialect, stopped)) {
        return true;
    }
    if(stopped || input.suffix.empty()) {
        return false;
    }
    // Check header-context suffix buffers (host code after `#include`).
    if(auto it = input.buffers.find(input.suffix); it != input.buffers.end()) {
        llvm::StringRef buf = it->second;
        buf = buf.drop_front(vfs::bom_length(buf));
        if(text_invokes_macro(buf, 0, macro.name, dialect, stopped)) {
            return true;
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
    if(scope == EnclosingScope::Enum) {
        // LIMITATION: macro bodies written inside an enum definition cannot be
        // wrapped in a synthetic function or block.
        return std::nullopt;
    }

    std::string body_slice = text.slice(macro.body_begin, offset).str();
    llvm::SmallVector<Token, 32> body_tokens;
    auto [sanitized, runs] = sanitize_body(body_slice, macro, dialect, body_tokens);

    const auto& words = keywords(dialect);
    std::vector<std::string> type_params;
    std::vector<std::string> value_params;
    llvm::StringSet<> seen_params;

    auto add_param = [&](llvm::StringRef name) {
        if(name.empty() || !seen_params.insert(name).second) {
            return;
        }
        // Preprocessor parameter lists allow language keywords (e.g.
        // `#define F(class)`), which would break a synthetic declaration.
        if(keyword_kind(name, words) != clang::tok::identifier) {
            return;
        }
        if(param_used_as_type(name, body_slice, body_tokens, words)) {
            type_params.push_back(name.str());
        } else {
            value_params.push_back(name.str());
        }
    };
    for(const auto& param: macro.params) {
        add_param(param);
    }
    if(macro.variadic) {
        add_param("__VA_ARGS__");
    }

    BodyForm form = BodyForm::Statements;
    if(scope == EnclosingScope::Namespace || scope == EnclosingScope::ExternC) {
        form = classify_top_level_body(body_slice, body_tokens, words);
    }

    std::string prefix_code;
    std::string suffix_code;

    if(form == BodyForm::TopLevelNamespace) {
        // Bare namespace declaration at namespace scope.
    } else if(form == BodyForm::TopLevelFunctionDef) {
        if(dialect.CPlusPlus) {
            if(scope == EnclosingScope::ExternC && !type_params.empty()) {
                prefix_code += R"(extern "C++" { )";
                suffix_code = " }";
            }
            if(!type_params.empty()) {
                prefix_code += "template <";
                for(auto [idx, name]: views::enumerate(type_params)) {
                    if(idx != 0) {
                        prefix_code += ", ";
                    }
                    prefix_code += "typename ";
                    prefix_code += name;
                }
                prefix_code += "> ";
            }
            prefix_code += "struct __clice_macro { ";
            suffix_code = " };" + suffix_code;
        }
    } else if(scope == EnclosingScope::Block) {
        if(type_params.empty() && value_params.empty()) {
            prefix_code = "{ ";
            suffix_code = " }";
        } else if(dialect.CPlusPlus14) {
            prefix_code = "(void)[&]";
            if(dialect.CPlusPlus20 && !type_params.empty()) {
                prefix_code += "<";
                for(auto [idx, name]: views::enumerate(type_params)) {
                    if(idx != 0) {
                        prefix_code += ", ";
                    }
                    prefix_code += "typename ";
                    prefix_code += name;
                }
                prefix_code += ">";
            }
            prefix_code += "(";
            for(auto [idx, name]: views::enumerate(value_params)) {
                if(idx != 0) {
                    prefix_code += ", ";
                }
                prefix_code += "auto&& ";
                prefix_code += name;
            }
            prefix_code += ") { ";
            if(!dialect.CPlusPlus20) {
                for(const auto& name: type_params) {
                    prefix_code += "using ";
                    prefix_code += name;
                    prefix_code += " = int; ";
                }
            }
            suffix_code = " };";
        } else {
            prefix_code = "{ ";
            for(const auto& name: type_params) {
                prefix_code += "typedef int ";
                prefix_code += name;
                prefix_code += "; ";
            }
            for(const auto& name: value_params) {
                prefix_code += "int ";
                prefix_code += name;
                prefix_code += " = 0; ";
            }
            suffix_code = " }";
        }
    } else {
        // Namespace, ExternC, Class, LocalClass.
        bool can_template = dialect.CPlusPlus && scope != EnclosingScope::LocalClass;
        bool has_params = !type_params.empty() || !value_params.empty();

        if(can_template && has_params) {
            if(scope == EnclosingScope::ExternC) {
                prefix_code += R"(extern "C++" { )";
                suffix_code = " }";
            }
            prefix_code += "template <";
            bool first_tparam = true;
            for(const auto& name: type_params) {
                if(!first_tparam) {
                    prefix_code += ", ";
                }
                first_tparam = false;
                prefix_code += "typename ";
                prefix_code += name;
            }
            for(std::size_t idx = 0; idx < value_params.size(); idx += 1) {
                if(!first_tparam) {
                    prefix_code += ", ";
                }
                first_tparam = false;
                prefix_code += std::format("typename __clice_T{}", idx);
            }
            prefix_code += "> void __clice_macro(";
            for(auto [idx, name]: views::enumerate(value_params)) {
                if(idx != 0) {
                    prefix_code += ", ";
                }
                prefix_code += std::format("__clice_T{}&& {}", idx, name);
            }
            prefix_code += ") { ";
            suffix_code = " }" + suffix_code;
        } else {
            prefix_code += "void __clice_macro(";
            for(auto [idx, name]: views::enumerate(value_params)) {
                if(idx != 0) {
                    prefix_code += ", ";
                }
                prefix_code += "int ";
                prefix_code += name;
            }
            prefix_code += ") { ";
            for(const auto& name: type_params) {
                prefix_code += dialect.CPlusPlus ? std::format("using {} = int; ", name)
                                                 : std::format("typedef int {}; ", name);
            }
            suffix_code = " }";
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
        .params_in_ast = form == BodyForm::Statements,
    };

    result.bytes.reserve(bom + macro.directive_begin + prefix_code.size() + sanitized.size() +
                         suffix_code.size());
    result.bytes.append(raw_bytes.take_front(bom + macro.directive_begin));
    result.bytes.append(prefix_code);
    result.bytes.append(sanitized);
    result.bytes.append(suffix_code);
    return result;
}

protocol::CompletionList macro_param_completion(const MacroBody& macro,
                                                llvm::StringRef text,
                                                std::uint32_t offset,
                                                const PositionMap& map,
                                                PositionEncoding encoding,
                                                const CodeCompletionOptions& options,
                                                const CompletionClient& client) {
    auto prefix = Prefix::from(text, offset);
    auto typed = map.range(prefix.typed, encoding);
    auto whole = map.range(prefix.whole, encoding);
    if(!typed || !whole) {
        return {};
    }

    std::vector<llvm::StringRef> names;
    llvm::StringSet<> seen;
    for(const auto& param: macro.params) {
        if(!param.empty() && seen.insert(param).second) {
            names.push_back(param);
        }
    }
    if(macro.variadic && seen.insert("__VA_ARGS__").second) {
        names.push_back("__VA_ARGS__");
    }

    FuzzyMatcher matcher(prefix.spelling);
    std::vector<protocol::CompletionItem> items;
    for(auto [index, name]: views::enumerate(names)) {
        auto score = matcher.match(name);
        if(!score) {
            continue;
        }
        protocol::CompletionItem item{
            .label = name.str(),
            .kind = protocol::CompletionItemKind::Variable,
            .sort_text = sort_text(*score * priority_weight(clang::CCP_LocalDeclaration),
                                   static_cast<std::uint32_t>(index)),
        };
        if(client.insert_replace && prefix.whole != prefix.typed) {
            item.text_edit = protocol::InsertReplaceEdit{
                .new_text = name.str(),
                .insert = *typed,
                .replace = *whole,
            };
        } else {
            item.text_edit = protocol::TextEdit{
                .range = *whole,
                .new_text = name.str(),
            };
        }
        items.push_back(std::move(item));
    }
    return completion_list(std::move(items), at_most(options.limit));
}

}  // namespace clice::feature
