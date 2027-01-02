module clice:syntax.lexer;

import :support.prelude;
import :syntax.token;

namespace clice {

struct RawDialectOptions {
    bool declspec = false;
    bool microsoft_ext = false;

    auto operator<=>(const RawDialectOptions&) const = default;
};

/// Serializable form of a raw lexer dialect, capturing its language, standard
/// and extension flags without re-parsing compile command flags.
struct DialectKey {
    std::uint8_t language = static_cast<std::uint8_t>(clang::Language::Unknown);
    std::uint16_t standard = static_cast<std::uint16_t>(clang::LangStandard::lang_unspecified);
    bool declspec = false;
    bool microsoft_ext = false;

    bool valid() const {
        return language != static_cast<std::uint8_t>(clang::Language::Unknown);
    }
};

/// Extract the serializable key of `dialect`.
DialectKey dialect_key(const clang::LangOptions& dialect);

/// The options a raw lex of `language` under `standard` runs with: the
/// language defaults plus what the driver turns on by default and they
/// leave off — the alternative operator names (`and`) in C++, `char8_t`
/// and modules from C++20, the GNU keywords (`typeof`) in GNU modes — and
/// line comments in every dialect. One object per dialect, alive for the
/// whole run: the dialect of text no compile reads.
const clang::LangOptions& raw_dialect(clang::Language language,
                                      clang::LangStandard::Kind standard,
                                      RawDialectOptions options = {});

/// Same, from a previously extracted `DialectKey` (must be valid).
const clang::LangOptions& raw_dialect(const DialectKey& key);

/// The dialect a raw lex of `path` runs in: `language` when the command
/// compiling the text is known, else by the extension — C for .c files,
/// Objective-C for .m and Objective-C++ for .mm ones, OpenCL C for .cl and
/// C++ for OpenCL for .clcpp ones, C++ otherwise. `standard` is the -std
/// value (-cl-std for OpenCL) of a command that compiles the text, when
/// known: a newer standard's extra keywords (`concept` in C++17 code)
/// would shadow identifiers. Absent, unknown or contradicting values fall
/// back to the driver's default standard — the dialect a -std-less command
/// compiles. With nothing known, that is C++'s, which lexes directive
/// lines, braces and statements as any dialect past C89 does.
const clang::LangOptions& dialect_of(llvm::StringRef path = {},
                                     std::optional<clang::Language> language = std::nullopt,
                                     llvm::StringRef standard = {},
                                     RawDialectOptions options = {});

/// The keyword table of the raw dialect of `dialect`'s language and
/// standard, built on first use and alive for the whole run.
const clang::IdentifierTable& keywords(const clang::LangOptions& dialect);

/// What the word `word` lexes as where `keywords` holds the keywords
/// (keywords(), or a compile's own identifier table): a keyword's kind, an
/// alternative operator name's (`and`) the punctuator it spells, else
/// `identifier`.
TokenKind keyword_kind(llvm::StringRef word, const clang::IdentifierTable& keywords);

/// What `token` of `content` lexes as: a raw identifier its keyword_kind,
/// line splices folded away; any other token its kind.
TokenKind lexed_kind(const Token& token,
                     llvm::StringRef content,
                     const clang::IdentifierTable& keywords);

/// A character of an identifier as the lexer reads one: `$` included, and
/// the bytes of multi-byte UTF-8 sequences, as clang accepts extended
/// characters in identifiers.
inline bool is_identifier_char(char c) {
    return clang::isAsciiIdentifierContinue(c, /*AllowDollar=*/true) ||
           static_cast<unsigned char>(c) >= 0x80;
}

struct LexerOptions {
    /// Emit comment tokens instead of dropping them.
    bool keep_comments = false;
};

/// Whether a directive keyword takes a header-name argument: `#include`,
/// `#include_next`, `#import` and `#embed`. The lexer switches to
/// header-name mode after one, and every consumer hunting the filename
/// token keys on the same set.
inline bool takes_header_name(llvm::StringRef keyword) {
    return keyword == "include" || keyword == "include_next" || keyword == "import" ||
           keyword == "embed";
}

/// A pull-style wrapper over clang's raw lexer with just enough
/// preprocessor awareness for scanning: directive lines are terminated by
/// eod tokens, directive keywords are flagged via Token::is_pp_keyword, and
/// header-name arguments (after #include/#embed keywords and inside the
/// parentheses of the __has_include family) are lexed as single
/// header_name tokens.
class Lexer {
public:
    using Options = LexerOptions;

    /// `content` must end at a NUL terminator (clang's raw lexer reads it
    /// as its end sentinel): full buffers and suffix slices are fine, but
    /// never pass a prefix slice — bound the lexing logically instead.
    Lexer(llvm::StringRef content, const clang::LangOptions& dialect, Options options = {});

    Lexer(const Lexer&) = delete;
    Lexer(Lexer&&) = delete;
    Lexer& operator=(const Lexer&) = delete;
    Lexer& operator=(Lexer&&) = delete;

    ~Lexer();

    void lex(Token& token);

    Token last();
    Token next();
    Token advance();

    Token advance_until(TokenKind kind);

private:
    /// Where the last token other than eod ended.
    std::uint32_t lexed_end = 0;
    bool parse_pp_keyword = false;
    bool parse_header_name = false;
    bool after_has_include = false;
    bool module_declaration_context = true;
    bool pending_start_of_line = false;

    Token last_token;
    Token current_token;
    std::optional<Token> next_token;
    llvm::StringRef content;
    std::unique_ptr<clang::Lexer> lexer;
};

}  // namespace clice
