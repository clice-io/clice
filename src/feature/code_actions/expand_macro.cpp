module clice;

import :compile.compilation;
import :compile.directive;
import :feature.code_actions.action;
import :syntax.lexer;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// The expansion `joined`, tokens a space apart, spaced as clang-format's
/// LLVM style spaces it in place of the invocation at `invocation` in
/// `content`, and laid on one line, as the invocation was; a style the
/// file configures lays out the lines it lands on afterwards
/// (format_actions). Only the spaces between its own tokens change: the
/// statement around it tells whether a leading `-` or `&` is unary, and the
/// spaces around it keep it from running into its neighbours.
std::string spaced(llvm::StringRef content, LocalSourceRange invocation, llvm::StringRef joined) {
    auto style = clang::format::getLLVMStyle();
    style.ColumnLimit = 0;
    style.BreakStringLiterals = false;
    auto code = (content.take_front(invocation.begin) + " " + joined + " " +
                 content.drop_front(invocation.end))
                    .str();
    auto begin = invocation.begin + 1;
    auto end = begin + static_cast<std::uint32_t>(joined.size());
    // A line break clang-format puts between two tokens is a space here; a
    // token's own (a raw string's) stays.
    clang::tooling::Replacements inner;
    for(const auto& replacement:
        clang::format::reformat(style, code, {clang::tooling::Range(begin, joined.size())})) {
        auto offset = replacement.getOffset();
        if(offset > begin && offset + replacement.getLength() < end) {
            auto text = replacement.getReplacementText();
            llvm::cantFail(
                inner.add(clang::tooling::Replacement(replacement.getFilePath(),
                                                      offset - begin,
                                                      replacement.getLength(),
                                                      text.contains('\n') ? " " : text)));
        }
    }
    return llvm::cantFail(clang::tooling::applyAllReplacements(joined, inner));
}

/// Whether `left` written right before `right` lexes as other tokens:
/// `-` `-` as a decrement, `/` `*` as a comment, `:` `::` as `::` `:`.
bool glues(llvm::StringRef left, llvm::StringRef right, const clang::LangOptions& options) {
    auto text = (left + right).str();
    Lexer lexer(text, options, {.keep_comments = true});
    return lexer.advance().range.end != left.size();
}

/// Whether `text` lexes as a single token, as a `##` paste must form.
bool one_token(llvm::StringRef text, const clang::LangOptions& options) {
    auto copy = text.str();
    Lexer lexer(copy, options, {.keep_comments = true});
    auto token = lexer.advance();
    return !token.is_eof() && token.range.end == text.size() && lexer.advance().is_eof();
}

bool is_character_literal(TokenKind kind) {
    using enum clang::tok::TokenKind;
    return ranges::contains(std::array{char_constant,
                                       wide_char_constant,
                                       utf8_char_constant,
                                       utf16_char_constant,
                                       utf32_char_constant},
                            kind);
}

/// The macro's body with the invocation's arguments put in for its
/// parameters, as written, and the macro invocations it holds left as
/// they are: what the preprocessor rescans after one replacement, but
/// with each argument as written rather than macro-expanded first.
class OneLevel {
public:
    /// `invocation` is the macro's own: its name through the `)` closing
    /// its arguments.
    OneLevel(CompilationUnit& unit,
             llvm::ArrayRef<Token> invocation,
             const clang::MacroInfo& macro) :
        unit(unit), focus(unit.focus_file()), invocation(invocation), macro(macro) {}

    /// Nullopt for a builtin macro, a directive among the arguments, and a
    /// `##` pasting no single token.
    std::optional<std::vector<std::string>> run() {
        if(macro.isBuiltinMacro() || (macro.isFunctionLike() && !split_arguments())) {
            return std::nullopt;
        }
        auto body = flattened_body();
        if(!body) {
            return std::nullopt;
        }
        for(std::size_t index = 0; index < body->size(); index += 1) {
            const auto& token = (*body)[index];
            if(token.is(clang::tok::hashat)) {
                return std::nullopt;
            }
            if(macro.isFunctionLike() && token.is(clang::tok::hash)) {
                // Assembler-with-cpp keeps a `#` before anything else.
                auto param = index + 1 < body->size() ? parameter((*body)[index + 1]) : -1;
                if(param < 0 || !emit(stringized(arguments[param]))) {
                    return std::nullopt;
                }
                index += 1;
                continue;
            }
            if(token.is(clang::tok::hashhash)) {
                // `, ## __VA_ARGS__` drops the comma before a variadic
                // argument left out and pastes nothing otherwise.
                if(macro.isVariadic() && index > 0 && (*body)[index - 1].is(clang::tok::comma) &&
                   index + 1 < body->size() &&
                   parameter((*body)[index + 1]) == macro.getNumParams() - 1) {
                    if(variadic_omitted) {
                        words.pop_back();
                    }
                    continue;
                }
                paste = !placemarker;
                continue;
            }
            if(auto param = parameter(token); param >= 0) {
                const auto& argument = arguments[param];
                if(argument.empty()) {
                    if(paste) {
                        paste = false;
                    } else {
                        placemarker = true;
                    }
                    continue;
                }
                for(const auto& word: argument) {
                    if(!emit(spelling(word))) {
                        return std::nullopt;
                    }
                }
                continue;
            }
            if(!emit(unit.token_spelling(token.getLocation()))) {
                return std::nullopt;
            }
        }
        return std::move(words);
    }

private:
    /// The arguments between the invocation's parentheses, comments left
    /// out, one per parameter: the variadic one takes the rest, commas
    /// and all, and one not passed is empty. False when a directive lies
    /// inside the invocation.
    bool split_arguments() {
        arguments.resize(macro.getNumParams());
        if(arguments.empty()) {
            return true;
        }
        auto inside = invocation.drop_front().drop_while(
            [](const Token& token) { return token.kind != clang::tok::l_paren; });
        std::size_t current = 0;
        std::uint32_t depth = 0;
        for(const auto& token: inside.drop_front().drop_back()) {
            if(token.is_eod()) {
                return false;
            }
            if(token.kind == clang::tok::comment) {
                continue;
            }
            if(token.kind == clang::tok::l_paren) {
                depth += 1;
            } else if(token.kind == clang::tok::r_paren) {
                depth -= 1;
            } else if(token.kind == clang::tok::comma && depth == 0 &&
                      current + 1 < arguments.size()) {
                current += 1;
                continue;
            }
            arguments[current].push_back(token);
        }
        // A macro whose arguments are all variadic gets none from `()`, but
        // in strict C, which keeps the comma.
        const auto& options = unit.lang_options();
        variadic_omitted =
            macro.isVariadic() &&
            (arguments.size() > 1 ? current + 1 < arguments.size()
                                  : arguments.back().empty() && !(options.C99 && !options.GNUMode));
        return true;
    }

    /// The body with each `__VA_OPT__(...)` replaced by what it holds when
    /// the variadic argument has tokens, by nothing otherwise. Nullopt for
    /// one the operators touch.
    std::optional<llvm::SmallVector<clang::Token>> flattened_body() {
        llvm::SmallVector<clang::Token> body;
        auto tokens = macro.tokens();
        for(std::size_t index = 0; index < tokens.size(); index += 1) {
            const auto& token = tokens[index];
            // `__VA_OPT__` is a name of its own outside a variadic macro.
            auto* identifier = token.getIdentifierInfo();
            if(!macro.isVariadic() || !identifier || identifier->getName() != "__VA_OPT__") {
                body.push_back(token);
                continue;
            }
            if(index + 1 >= tokens.size() || !tokens[index + 1].is(clang::tok::l_paren)) {
                return std::nullopt;
            }
            auto operators = [](const clang::Token& near) {
                return near.isOneOf(clang::tok::hash, clang::tok::hashhash, clang::tok::hashat);
            };
            if(index > 0 && operators(tokens[index - 1])) {
                return std::nullopt;
            }
            std::size_t close = index + 2;
            for(std::uint32_t depth = 1; close < tokens.size(); close += 1) {
                if(tokens[close].is(clang::tok::l_paren)) {
                    depth += 1;
                } else if(tokens[close].is(clang::tok::r_paren)) {
                    depth -= 1;
                    if(depth == 0) {
                        break;
                    }
                }
            }
            if(close >= tokens.size() ||
               (close + 1 < tokens.size() && operators(tokens[close + 1]))) {
                return std::nullopt;
            }
            auto content = tokens.slice(index + 2, close - index - 2);
            if(!content.empty() && (content.front().is(clang::tok::hashhash) ||
                                    content.back().is(clang::tok::hashhash))) {
                return std::nullopt;
            }
            if(!arguments.back().empty()) {
                body.append(content.begin(), content.end());
            }
            index = close;
        }
        return body;
    }

    /// The parameter `token` names, -1 for none.
    int parameter(const clang::Token& token) const {
        auto* identifier = token.getIdentifierInfo();
        return identifier && macro.isFunctionLike() ? macro.getParameterNum(identifier) : -1;
    }

    std::string spelling(const Token& token) {
        return unit.token_spelling(focus.location(token.range.begin));
    }

    /// The string `#` makes of an argument: its tokens as written, one
    /// space wherever blanks or a comment part two, and the quotes and
    /// backslashes of its literals escaped.
    std::string stringized(llvm::ArrayRef<Token> argument) {
        std::string text;
        for(auto [index, token]: views::enumerate(argument)) {
            if(index > 0 && argument[index - 1].range.end != token.range.begin) {
                text += ' ';
            }
            auto word = spelling(token);
            auto kind = focus.kind(token);
            text += clang::tok::isStringLiteral(kind) || is_character_literal(kind)
                        ? clang::Lexer::Stringify(word)
                        : word;
        }
        return "\"" + text + "\"";
    }

    /// Append a token, pasted onto the last one after a `##`; false when
    /// the paste forms no single token.
    bool emit(std::string text) {
        placemarker = false;
        if(paste) {
            paste = false;
            auto pasted = words.back() + text;
            if(!one_token(pasted, unit.lang_options())) {
                return false;
            }
            words.back() = std::move(pasted);
            return true;
        }
        words.push_back(std::move(text));
        return true;
    }

private:
    CompilationUnit& unit;

    FocusFile focus;

    llvm::ArrayRef<Token> invocation;

    const clang::MacroInfo& macro;

    std::vector<std::vector<Token>> arguments;

    std::vector<std::string> words;

    /// A `##` waits for the token it pastes onto the last one.
    bool paste = false;

    /// The last operand produced nothing: a `##` after it pastes nothing.
    bool placemarker = false;

    /// The invocation leaves the variadic argument out, not even empty: a
    /// `, ##` before it drops the comma.
    bool variadic_omitted = false;
};

/// The tokens of the invocation itself, its name through the `)` closing
/// its arguments: the expansion takes in the tokens after it a rescan of
/// its replacement consumed too (`ALIAS(1)` of `#define ALIAS ID`).
llvm::ArrayRef<Token> own_invocation(llvm::ArrayRef<Token> spelled, const clang::MacroInfo& macro) {
    if(!macro.isFunctionLike()) {
        return spelled.take_front(1);
    }
    std::uint32_t depth = 0;
    for(auto [index, token]: views::enumerate(spelled)) {
        if(token.kind == clang::tok::l_paren) {
            depth += 1;
        } else if(token.kind == clang::tok::r_paren) {
            depth -= 1;
            if(depth == 0) {
                return spelled.take_front(static_cast<std::size_t>(index) + 1);
            }
        }
    }
    return spelled;
}

/// The definition the invocation whose name is at `name` expands.
const clang::MacroInfo* invoked_macro(CompilationUnit& unit, clang::SourceLocation name) {
    for(const auto& reference: unit.directives()[unit.focus_file().file()].macros) {
        if(reference.kind == MacroRef::Ref && reference.loc == name) {
            return reference.macro;
        }
    }
    return nullptr;
}

}  // namespace

void expand_macro(CompilationUnit& unit, LocalSourceRange selection, std::vector<CodeAction>& out) {
    auto focus = unit.focus_file();
    auto& tokens = focus.tokens();
    auto touching = tokens.spelled_touching(focus.location(selection.begin));
    if(touching.empty()) {
        return;
    }
    const auto& options = unit.lang_options();
    auto content = focus.content();
    auto spelled = tokens.spelled();
    for(const auto& expansion: tokens.expansions_overlapping(touching)) {
        // A macro named after a keyword (`#define inline`) stays as written.
        const auto& name = expansion.spelled.front();
        if(focus.kind(name) != clang::tok::identifier) {
            continue;
        }
        auto begin = name.range.begin;
        auto end = expansion.spelled.back().range.end;
        auto first = static_cast<std::size_t>(expansion.spelled.begin() - spelled.begin());
        auto gap = [&](std::size_t index) {
            return content.slice(spelled[index - 1].range.end, spelled[index].range.begin);
        };
        // Macro references in a directive (`#if GUARD`) expand to nothing
        // in the token stream.
        if(focus.lexical().directive_at(content, begin)) {
            continue;
        }
        // The text replacing the tokens up to `last` lands between the
        // tokens written flush against them, which must not run into it
        // either; the end of a directive on the line before is its line
        // break, not one of them.
        std::optional<llvm::StringRef> preceding;
        if(first > 0 && gap(first).empty() && !spelled[first - 1].is_eod()) {
            preceding = spelled[first - 1].text(content);
        }
        auto macro_name = unit.token_spelling(focus.location(name.range.begin));
        auto replacement = [&](llvm::ArrayRef<std::string> words, std::size_t last) {
            LocalSourceRange replaced{begin, spelled[last - 1].range.end};
            auto text = spaced(content, replaced, llvm::join(words, " "));
            std::optional<llvm::StringRef> following;
            if(last < spelled.size() && gap(last).empty()) {
                following = spelled[last].text(content);
            }
            auto head = words.empty() ? following : std::optional<llvm::StringRef>(words.front());
            if(preceding && head && glues(*preceding, *head, options)) {
                text.insert(text.begin(), ' ');
            }
            if(following && !words.empty() && glues(words.back(), *following, options)) {
                text += ' ';
            }
            return TextReplacement{replaced, std::move(text)};
        };

        llvm::SmallVector<std::string> words;
        for(const auto& token: expansion.expanded) {
            words.push_back(unit.token_spelling(token.location()));
        }
        // The preprocessor rescans an expansion with the macro turned off:
        // its name left in the tokens would expand again where the text
        // replaces the invocation.
        if(ranges::contains(words, macro_name)) {
            return;
        }
        // A pragma the expansion executes leaves no token behind.
        if(!ranges::any_of(unit.directives()[focus.file()].pragma_operators,
                           [&](clang::SourceLocation loc) {
                               auto offset = unit.produced_at(loc).offset;
                               return begin <= offset && offset < end;
                           })) {
            out.push_back(CodeAction{
                .title = std::format("Expand macro '{}'", macro_name),
                .kind = action_kind::expand_macro,
                .edits = {replacement(words, first + expansion.spelled.size())},
            });
        }

        const auto* macro = invoked_macro(unit, focus.location(begin));
        if(!macro) {
            return;
        }
        auto invocation = own_invocation(expansion.spelled, *macro);
        auto level = OneLevel(unit, invocation, *macro).run();
        if(!level || ranges::contains(*level, macro_name) ||
           (invocation.size() == expansion.spelled.size() && ranges::equal(*level, words))) {
            return;
        }
        out.push_back(CodeAction{
            .title = std::format("Expand macro '{}' one level", macro_name),
            .kind = action_kind::expand_macro_one_level,
            .edits = {replacement(*level, first + invocation.size())},
        });
        return;
    }
}

}  // namespace clice::feature::action
