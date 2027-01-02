module clice;

import :feature.code_completion.cursor;
import :support.text;
import :syntax.lexer;
import :syntax.lexical_scan;

namespace clice::feature {

static bool is_module_name_char(char c) {
    return is_identifier_char(c) || c == '.' || c == ':';
}

/// Starting offset for single-line raw lexing before `offset`: the start of
/// the `#define` replacement list when `offset` sits inside one, else the
/// start of its logical line. Returns nullopt when `offset` is on a `#define`
/// directive before its replacement list (macro name or parameter list).
static std::optional<std::uint32_t> code_line_begin(llvm::StringRef text,
                                                    std::uint32_t offset,
                                                    const clang::LangOptions& dialect) {
    auto line_begin = logical_line_begin(text, offset);
    auto line = text.substr(line_begin);
    Lexer peek(line, dialect);
    auto first = peek.advance();
    if(first.is_directive_hash()) {
        auto second = peek.advance();
        if(second.is_identifier() && unspliced(second.text(line)) == "define") {
            if(auto macro = macro_body_at(text, offset, dialect)) {
                return macro->body_begin;
            }
            // Only block when the `#` is a real directive; if a multi-line
            // comment or raw string merely contained `#define` before ending on
            // this line (`/*\n#define FAKE */ s.|`), resume scanning after it.
            auto hash_offset = line_begin + first.range.begin;
            Lexer full(text, dialect, {.keep_comments = true});
            for(auto token = full.advance(); !token.is_eof() && token.range.begin <= hash_offset;
                token = full.advance()) {
                if(token.range.begin == hash_offset && token.is_directive_hash()) {
                    return std::nullopt;
                }
                if(token.range.begin < hash_offset && token.range.end > hash_offset) {
                    return token.range.end <= offset ? std::optional(token.range.end)
                                                     : std::nullopt;
                }
            }
            return std::nullopt;
        }
    }
    return line_begin;
}

bool follows_access_operator(llvm::StringRef text,
                             std::uint32_t offset,
                             const clang::LangOptions& dialect) {
    auto start = code_line_begin(text, offset, dialect);
    if(!start) {
        return false;
    }
    auto line = text.substr(*start);
    auto end = offset - *start;
    Token before;
    Token last;
    Lexer lexer(line, dialect);
    for(auto token = lexer.advance(); !token.is_eof() && token.range.end <= end;
        token = lexer.advance()) {
        if(!token.is_eod()) {
            before = last;
            last = token;
        }
    }
    if(!last.valid() || last.range.end != end) {
        return false;
    }
    if(last.kind == clang::tok::coloncolon || last.kind == clang::tok::arrow) {
        return true;
    }
    /// A pack ellipsis being typed lexes as periods.
    return last.kind == clang::tok::period &&
           !(before.kind == clang::tok::period && before.range.end == last.range.begin);
}

std::optional<WrittenScope> written_scope(llvm::StringRef text,
                                          std::uint32_t begin,
                                          const clang::LangOptions& dialect) {
    auto line_begin = code_line_begin(text, begin, dialect);
    if(!line_begin) {
        return std::nullopt;
    }
    auto line = text.substr(*line_begin);
    auto end = begin - *line_begin;
    llvm::SmallVector<Token> tokens;
    Lexer lexer(line, dialect);
    for(auto token = lexer.advance(); !token.is_eof() && token.range.end <= end;
        token = lexer.advance()) {
        if(!token.is_eod()) {
            tokens.push_back(token);
        }
    }
    // Back from the name: `::`, then a name before each `::` but a leading
    // one.
    auto& words = keywords(dialect);
    auto names = [&](const Token& token) {
        return token.is_identifier() &&
               keyword_kind(token.text(line), words) == clang::tok::identifier;
    };
    WrittenScope scope;
    auto rest = llvm::ArrayRef(tokens);
    if(rest.empty() || rest.back().kind != clang::tok::coloncolon || rest.back().range.end != end) {
        return std::nullopt;
    }
    while(!rest.empty() && rest.back().kind == clang::tok::coloncolon) {
        rest = rest.drop_back();
        if(rest.empty() || !names(rest.back())) {
            // A `::` no name precedes starts at the global scope, but after
            // a template's arguments or a parenthesized type, a type's.
            if(!rest.empty() && (rest.back().kind == clang::tok::greater ||
                                 rest.back().kind == clang::tok::r_paren ||
                                 rest.back().kind == clang::tok::r_square)) {
                return std::nullopt;
            }
            scope.global = true;
            return scope;
        }
        scope.segments.insert(scope.segments.begin(), rest.back().text(line));
        rest = rest.drop_back();
    }
    // A member access names a class's scope.
    if(!rest.empty() &&
       (rest.back().kind == clang::tok::period || rest.back().kind == clang::tok::arrow)) {
        return std::nullopt;
    }
    return scope;
}

bool opens_argument(llvm::StringRef text,
                    std::uint32_t after,
                    std::uint32_t brace,
                    bool comma,
                    const clang::LangOptions& dialect) {
    Lexer lexer(text.substr(after), dialect);
    auto next = lexer.advance();
    if(comma) {
        if(next.kind != clang::tok::comma) {
            return false;
        }
        next = lexer.advance();
    }
    return after + next.range.begin == brace;
}

std::vector<WrittenDesignator> written_designators(llvm::StringRef text,
                                                   std::uint32_t offset,
                                                   const clang::LangOptions& dialect) {
    struct Group {
        bool braces = false;
        std::vector<WrittenDesignator> designators;
    };

    std::vector<Group> groups;
    auto previous = clang::tok::unknown;
    bool directive = false;
    bool designator = false;
    bool after_field = false;
    Lexer lexer(text, dialect);
    for(auto token = lexer.advance(); !token.is_eof() && token.range.end <= offset;
        token = lexer.advance()) {
        if(token.is_directive_hash()) {
            directive = true;
        }
        if(directive) {
            directive = !token.is_eod();
            continue;
        }
        if(after_field &&
           (token.kind == clang::tok::period || token.kind == clang::tok::l_square)) {
            groups.back().designators.back().whole = false;
        }
        after_field = designator && token.is_identifier();
        if(after_field) {
            groups.back().designators.push_back({.field = token.text(text), .whole = true});
        }
        designator = token.kind == clang::tok::period && !groups.empty() && groups.back().braces &&
                     (previous == clang::tok::l_brace || previous == clang::tok::comma);
        switch(token.kind) {
            case clang::tok::l_brace: groups.push_back({.braces = true}); break;
            case clang::tok::l_paren:
            case clang::tok::l_square: groups.push_back({}); break;
            case clang::tok::r_brace:
            case clang::tok::r_paren:
            case clang::tok::r_square:
                if(!groups.empty()) {
                    groups.pop_back();
                }
                break;
            default: break;
        }
        previous = token.kind;
    }
    if(!designator) {
        return {};
    }
    return std::move(groups.back().designators);
}

CompletionName completion_name(llvm::StringRef text,
                               std::uint32_t offset,
                               const clang::LangOptions& dialect) {
    // LIMITATION: after `namespace kota::` clang completes the global scope's
    // names, not the namespaces nested in `kota`, so typing any nested
    // namespace definition gets the wrong candidates; a line opening with
    // `namespace` would have its own context here (clice-io/clice#1057 item 7).
    //
    // Only a line opening with a directive, an import or a module
    // declaration has a context, and only then is the text before it lexed,
    // for the comment the line may be in.
    auto line = text.substr(logical_line_begin(text, offset));
    auto opening = Lexer(line, dialect).advance();
    auto word = opening.is_identifier() ? opening.text(line) : llvm::StringRef();
    if(!opening.is_directive_hash() && word != "import" && word != "export" && word != "module") {
        return {};
    }

    // The tokens of the logical line the cursor is on, through its end. The
    // cursor applies as a logical bound: a keyword must end at or before it
    // to count as typed.
    llvm::SmallVector<Token, 16> tokens;
    // The conditional blocks the lines before it leave open, innermost
    // last: whether each has taken its `#else`.
    llvm::SmallVector<bool, 8> open;
    {
        Lexer lexer(text, dialect);
        auto track = [&] {
            if(tokens.size() < 2 || !tokens[0].is_directive_hash() || !tokens[1].is_identifier()) {
                return;
            }
            auto name = tokens[1].text(text);
            if(name == "if" || name == "ifdef" || name == "ifndef") {
                open.push_back(false);
            } else if(name == "else" && !open.empty()) {
                open.back() = true;
            } else if(name == "endif" && !open.empty()) {
                open.pop_back();
            }
        };
        for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
            if(token.is_at_start_of_line) {
                if(token.range.begin > offset) {
                    break;
                }
                track();
                tokens.clear();
            }
            tokens.push_back(token);
        }
    }
    if(tokens.empty()) {
        return {};
    }
    if(tokens.back().is_eod()) {
        if(offset > tokens.back().range.begin) {
            return {};
        }
    } else if(text.slice(tokens.back().range.begin, offset).contains('\n') &&
              logical_line_begin(text, offset) >
                  logical_line_begin(text, tokens.front().range.begin)) {
        return {};
    }
    auto before_cursor = [&](const Token& token) {
        return token.range.end <= offset;
    };
    // The line's tokens after the one at `index`, eod and all.
    auto after = [&](std::size_t index) {
        return llvm::ArrayRef(tokens).drop_front(index + 1);
    };

    auto& first = tokens.front();
    // A header name half typed after the token at `index`, an include's
    // keyword or the `(` of `__has_include(`: from the token after it, past
    // the comments between, taken textually up to the cursor. In
    // `__has_include(` the name ends at the parenthesis closing the call.
    auto header_name = [&](std::size_t index, bool parenthesized) -> CompletionName {
        auto begin = tokens[index].range.end;
        if(auto rest = after(index);
           !rest.empty() && !rest.front().is_eod() && rest.front().range.begin <= offset) {
            begin = rest.front().range.begin;
        }
        auto argument = text.slice(begin, offset).ltrim();
        CompletionName::Kind kind;
        if(argument.consume_front("\"")) {
            kind = CompletionName::Kind::IncludeQuoted;
        } else if(argument.consume_front("<")) {
            kind = CompletionName::Kind::IncludeAngled;
        } else {
            return {};
        }
        auto slash = argument.rfind('/');
        auto component = slash == llvm::StringRef::npos ? argument : argument.drop_front(slash + 1);
        // A closed directive may name a file with spaces; an unclosed one
        // ends its name at the first space.
        char closer = kind == CompletionName::Kind::IncludeQuoted ? '"' : '>';
        auto line = text.slice(offset, text.find_first_of("\r\n", offset));
        if(parenthesized) {
            line = line.take_until([](char c) { return c == ')'; });
        }
        bool closed = line.contains(closer);
        auto end = offset;
        while(end < offset + line.size() && text[end] != '/' && text[end] != closer &&
              (closed || !clang::isWhitespace(text[end]))) {
            end += 1;
        }
        return {kind,
                argument.str(),
                LocalSourceRange(offset - static_cast<std::uint32_t>(component.size()), end),
                closed};
    };

    if(first.is_directive_hash() && before_cursor(first)) {
        using enum CompletionName::Conditional;
        auto conditional = open.empty() ? None : open.back() ? Else : Open;
        if((tokens.size() < 2 || tokens[1].is_eod()) &&
           ranges::all_of(text.slice(first.range.end, offset), clang::isHorizontalWhitespace)) {
            return {
                .kind = CompletionName::Kind::Directive,
                .replace = {offset, offset},
                .conditional = conditional,
            };
        }
        if(tokens[1].is_identifier() && tokens[1].range.begin <= offset &&
           offset <= tokens[1].range.end) {
            return {
                .kind = CompletionName::Kind::Directive,
                .prefix = text.slice(tokens[1].range.begin, offset).str(),
                .replace = tokens[1].range,
                .conditional = conditional,
            };
        }
        if(!tokens[1].is_identifier() || !before_cursor(tokens[1])) {
            return {};
        }
        auto& keyword = tokens[1];
        auto name = keyword.text(text);
        CompletionName result;
        if(name == "include" || name == "include_next") {
            result = header_name(1, /*parenthesized=*/false);
        } else if(name == "if" || name == "elif") {
            // In a condition, a `__has_include(` whose header name the cursor
            // is in: the lexer reads a whole one as a single token.
            std::optional<std::size_t> paren;
            bool after_has_include = false;
            for(std::size_t index = 2; index < tokens.size(); index += 1) {
                auto& token = tokens[index];
                if(token.is_eod() || !before_cursor(token)) {
                    break;
                }
                if(after_has_include && token.kind == clang::tok::l_paren) {
                    paren = index;
                } else if(token.is_header_name()) {
                    paren.reset();
                }
                after_has_include =
                    token.is_identifier() && (token.text(text) == "__has_include" ||
                                              token.text(text) == "__has_include_next");
            }
            if(paren) {
                result = header_name(*paren, /*parenthesized=*/true);
            }
        }
        result.directive = name.str();
        return result;
    }

    // `[export] import` opening a logical line always means an import
    // statement, and `module` a module declaration; lexing (instead of
    // textual matching) rules out longer identifiers like `importlib` and
    // sees through comments. An interface's `export module` declares a
    // name of its own: nothing to complete.
    bool exported = first.is_identifier() && before_cursor(first) && first.text(text) == "export";
    std::size_t at = exported ? 1 : 0;
    if(at >= tokens.size() || !tokens[at].is_identifier() || !before_cursor(tokens[at])) {
        return {};
    }
    auto& keyword = tokens[at];
    CompletionName::Kind kind;
    if(keyword.text(text) == "import") {
        kind = CompletionName::Kind::Import;
    } else if(keyword.text(text) == "module" && !exported) {
        kind = CompletionName::Kind::ModuleDeclaration;
    } else {
        return {};
    }

    if(ranges::any_of(tokens, [&](const Token& token) {
           return token.kind == clang::tok::semi && before_cursor(token);
       })) {
        return {};
    }

    // `import->x` in C is a member access on a variable named `import`,
    // and `module.x` one on `module`. The name begins past the comments
    // after the keyword.
    auto begin = keyword.range.end;
    if(auto rest = after(at);
       !rest.empty() && !rest.front().is_eod() && rest.front().range.begin <= offset) {
        begin = rest.front().range.begin;
    }
    auto prefix = text.slice(begin, offset).ltrim();
    if(!ranges::all_of(
           prefix,
           [](char c) { return is_module_name_char(c) || clang::isHorizontalWhitespace(c); }) ||
       prefix.starts_with(".")) {
        return {};
    }
    auto end = offset;
    while(end < text.size() && is_module_name_char(text[end])) {
        end += 1;
    }
    // A semicolon before the cursor ended the statement above, so one on
    // the rest of the line, past comments and attributes, closes this one.
    bool closed = ranges::any_of(after(at),
                                 [](const Token& token) { return token.kind == clang::tok::semi; });
    return {kind,
            prefix.str(),
            LocalSourceRange(offset - static_cast<std::uint32_t>(prefix.size()), end),
            closed};
}

std::optional<MacroBody> macro_body_at(llvm::StringRef text,
                                       std::uint32_t offset,
                                       const clang::LangOptions& dialect) {
    assert(offset <= text.size());

    auto line_begin = logical_line_begin(text, offset);
    auto line = text.substr(line_begin);
    {
        Lexer peek(line, dialect);
        auto first = peek.advance();
        if(!first.is_directive_hash()) {
            return std::nullopt;
        }
        auto second = peek.advance();
        if(!second.is_identifier() || unspliced(second.text(line)) != "define") {
            return std::nullopt;
        }
    }

    // Lex the full buffer (retaining comments) to verify the `#define` is a
    // real directive and the cursor does not lie inside a comment or literal.
    llvm::SmallVector<Token, 32> tokens;
    {
        Lexer lexer(text, dialect, {.keep_comments = true});
        for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
            if(token.kind == clang::tok::comment) {
                auto spelling = token.text(text);
                bool closed_block =
                    spelling.starts_with("/*") && spelling.size() >= 4 && spelling.ends_with("*/");
                if(token.range.begin < offset &&
                   (offset < token.range.end || (!closed_block && offset == token.range.end))) {
                    return std::nullopt;
                }
                continue;
            }
            if(token.is_at_start_of_line) {
                if(token.range.begin > offset) {
                    break;
                }
                tokens.clear();
            }
            tokens.push_back(token);
        }
    }
    if(tokens.size() < 3 || !tokens[0].is_directive_hash() || !tokens[1].is_identifier() ||
       unspliced(tokens[1].text(text)) != "define" || !tokens[2].is_identifier() ||
       logical_line_begin(text, tokens.front().range.begin) != line_begin) {
        return std::nullopt;
    }

    std::uint32_t directive_end = static_cast<std::uint32_t>(text.size());
    if(tokens.back().is_eod()) {
        directive_end = tokens.back().range.begin;
        if(offset > directive_end) {
            return std::nullopt;
        }
    }

    llvm::SmallVector<Token, 32> words;
    for(std::size_t i = 1; i < tokens.size(); i += 1) {
        if(!tokens[i].is_eod()) {
            words.push_back(tokens[i]);
        }
    }
    auto def = macro_definition(words);
    if(!def || offset <= def->name.range.end) {
        return std::nullopt;
    }

    MacroBody result{
        .directive_begin = line_begin,
        .directive_end = directive_end,
        .name = unspliced(def->name.text(text)),
    };

    if(!def->parameters.empty()) {
        if(def->parameters.back().kind != clang::tok::r_paren ||
           offset < def->parameters.back().range.end) {
            return std::nullopt;
        }
        result.function_like = true;
        result.body_begin = def->parameters.back().range.end;
        auto inner = def->parameters.drop_front().drop_back();
        for(std::size_t i = 0; i < inner.size(); i += 1) {
            if(inner[i].kind == clang::tok::ellipsis) {
                bool named = i > 0 && inner[i - 1].is_identifier();
                if(!named) {
                    result.variadic = true;
                }
            } else if(inner[i].is_identifier()) {
                result.params.push_back(unspliced(inner[i].text(text)));
            }
        }
    } else {
        // An object-like macro requires separation between its name and body;
        // a token immediately glued to the name (e.g. `#define FOO.`) is not
        // yet a replacement list.
        if(!def->body.empty() && def->body.front().range.begin == def->name.range.end) {
            return std::nullopt;
        }
        result.body_begin = def->name.range.end;
    }

    for(const auto& token: def->body) {
        if(token.range.begin >= offset) {
            break;
        }
        auto spelling = token.text(text);
        if(token.is_header_name()) {
            bool closed =
                spelling.size() >= 2 && (spelling.ends_with('>') || spelling.ends_with('"'));
            if(offset < token.range.end || (!closed && offset == token.range.end)) {
                return std::nullopt;
            }
        } else if(clang::tok::isLiteral(token.kind) && token.kind != clang::tok::numeric_constant) {
            char quote = clang::tok::isStringLiteral(token.kind) ? '"' : '\'';
            bool closed = spelling.size() >= 2 && spelling.ends_with(quote);
            if(offset < token.range.end || (!closed && offset == token.range.end)) {
                return std::nullopt;
            }
        } else if(token.kind == clang::tok::unknown &&
                  (spelling.contains('"') || spelling.contains('\'')) &&
                  offset <= token.range.end) {
            return std::nullopt;
        }
    }

    auto is_pasteable = [](const Token& token) {
        return token.is_identifier() || token.kind == clang::tok::numeric_constant;
    };
    for(std::size_t i = 0; i < def->body.size(); i += 1) {
        const auto& token = def->body[i];
        if(token.range.begin <= offset && offset <= token.range.end && is_pasteable(token)) {
            bool left_of_paste =
                i + 1 < def->body.size() && def->body[i + 1].kind == clang::tok::hashhash;
            bool right_of_paste = i >= 2 && def->body[i - 1].kind == clang::tok::hashhash &&
                                  is_pasteable(def->body[i - 2]);
            if(left_of_paste || right_of_paste) {
                return std::nullopt;
            }
        }
    }

    if(result.function_like) {
        auto prefix_start = Prefix::from(text, offset).typed.begin;
        Token prev;
        for(const auto& token: def->body) {
            if(token.range.end > prefix_start) {
                break;
            }
            prev = token;
        }
        if(prev.valid() && prev.kind == clang::tok::hash) {
            result.stringizing = true;
        }
    }

    return result;
}

}  // namespace clice::feature
