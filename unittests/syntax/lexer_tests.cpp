module clice;

import :syntax.lexer;
import :unittests.utils;

namespace clice::testing {
namespace {

/// Drain the lexer and return every token before eof.
std::vector<Token> lex_all(Lexer& lexer) {
    std::vector<Token> tokens;
    while(true) {
        Token token = lexer.advance();
        if(token.is_eof()) {
            break;
        }
        tokens.push_back(token);
    }
    return tokens;
}

ZEST_SUITE(Lexer) {

ZEST_CASE(IgnoreComments) {
    llvm::StringRef content = "int x = 1; // comment";

    std::vector<TokenKind> kinds = {
        clang::tok::raw_identifier,
        clang::tok::raw_identifier,
        clang::tok::equal,
        clang::tok::numeric_constant,
        clang::tok::semi,
    };

    {
        Lexer lexer(content, dialect_of());
        auto tokens = lex_all(lexer);
        ZASSERT(tokens.size() == kinds.size());
        for(std::size_t i = 0; i < kinds.size(); i += 1) {
            ZASSERT(tokens[i].kind == kinds[i]);
        }
    }

    kinds.push_back(clang::tok::comment);

    {
        Lexer lexer(content, dialect_of(), {.keep_comments = true});
        auto tokens = lex_all(lexer);
        ZASSERT(tokens.size() == kinds.size());
        for(std::size_t i = 0; i < kinds.size(); i += 1) {
            ZASSERT(tokens[i].kind == kinds[i]);
        }
        ZASSERT(tokens.back().text(content) == "// comment");
    }
}

ZEST_CASE(TokenRanges) {
    llvm::StringRef content = "int foo = 42;";
    Lexer lexer(content, dialect_of());
    auto tokens = lex_all(lexer);

    ZASSERT(tokens.size() == 5U);
    ZASSERT(tokens[0].text(content) == "int");
    ZASSERT(tokens[1].text(content) == "foo");
    ZASSERT(tokens[1].range.begin == 4U);
    ZASSERT(tokens[1].range.end == 7U);
    ZASSERT(tokens[3].text(content) == "42");
    ZASSERT(tokens[4].text(content) == ";");
}

ZEST_CASE(LexInclude) {
    llvm::StringRef content = R"(
#include <iostream>
#include "gtest/test.h"
module;
int x = 1;
)";
    Lexer lexer(content, dialect_of());
    auto tokens = lex_all(lexer);

    std::vector<TokenKind> kinds = {
        clang::tok::hash,            // #
        clang::tok::raw_identifier,  // include
        clang::tok::header_name,     // <iostream>
        clang::tok::eod,
        clang::tok::hash,            // #
        clang::tok::raw_identifier,  // include
        clang::tok::header_name,     // "gtest/test.h"
        clang::tok::eod,
        clang::tok::raw_identifier,  // module
        clang::tok::semi,            // ;
        clang::tok::eod,
        clang::tok::raw_identifier,  // int
        clang::tok::raw_identifier,  // x
        clang::tok::equal,           // =
        clang::tok::numeric_constant,
        clang::tok::semi,
    };

    ZASSERT(tokens.size() == kinds.size());
    for(std::size_t i = 0; i < kinds.size(); i += 1) {
        ZASSERT(tokens[i].kind == kinds[i]);
    }

    ZASSERT(tokens[2].text(content) == "<iostream>");
    ZASSERT(tokens[1].is_pp_keyword);
    ZASSERT(tokens[6].text(content) == R"("gtest/test.h")");
    ZASSERT(tokens[8].is_pp_keyword);
}

ZEST_CASE(ObjectiveCDialects) {
    const auto& objc = dialect_of("shape.m", std::nullopt, "c11");
    ZEXPECT(objc.ObjC == 1U);
    ZEXPECT(objc.CPlusPlus == 0U);
    ZEXPECT(objc.LangStd == clang::LangStandard::lang_c11);
    const auto& objcxx = dialect_of("shape.mm", std::nullopt, "c11");
    ZEXPECT(objcxx.ObjC == 1U);
    ZEXPECT(objcxx.CPlusPlus == 1U);
    ZEXPECT(objcxx.LangStd ==
            clang::getDefaultLanguageStandard(clang::Language::CXX, llvm::Triple()));
    ZEXPECT(dialect_of("shape.h", clang::Language::ObjC).ObjC == 1U);
    ZEXPECT(dialect_of("shape.c").ObjC == 0U);
}

ZEST_CASE(OpenCLDialects) {
    const auto& opencl = dialect_of("kernel.cl");
    ZEXPECT(opencl.OpenCL == 1U);
    ZEXPECT(opencl.OpenCLCPlusPlus == 0U);
    ZEXPECT(keyword_kind("__kernel", keywords(opencl)) != clang::tok::identifier);
    ZEXPECT(keyword_kind("__kernel", keywords(dialect_of("kernel.cpp"))) == clang::tok::identifier);
    ZEXPECT(dialect_of("kernel.clcpp").OpenCLCPlusPlus == 1U);
    ZEXPECT(dialect_of("kernel.clcpp").LangStd == clang::LangStandard::lang_openclcpp10);
    ZEXPECT(dialect_of("kernel.clcpp", std::nullopt, "clc++2021").LangStd ==
            clang::LangStandard::lang_openclcpp2021);
}

ZEST_CASE(DeclSpecDialects) {
    const auto& plain = dialect_of("main.cpp");
    ZEXPECT(keyword_kind("__declspec", keywords(plain)) == clang::tok::identifier);
    ZEXPECT(keyword_kind("_declspec", keywords(plain)) == clang::tok::identifier);

    const auto& declspec = dialect_of("main.cpp", std::nullopt, {}, {.declspec = true});
    ZEXPECT(keyword_kind("__declspec", keywords(declspec)) == clang::tok::kw___declspec);
    ZEXPECT(keyword_kind("_declspec", keywords(declspec)) == clang::tok::identifier);

    const auto& ms =
        dialect_of("main.cpp", std::nullopt, {}, {.declspec = true, .microsoft_ext = true});
    ZEXPECT(keyword_kind("__declspec", keywords(ms)) == clang::tok::kw___declspec);
    ZEXPECT(keyword_kind("_declspec", keywords(ms)) == clang::tok::kw___declspec);
}

ZEST_CASE(DigitSeparator) {
    llvm::StringRef content = "x = 1'000, y";
    Lexer lexer(content, dialect_of());
    auto tokens = lex_all(lexer);
    ZASSERT(tokens.size() == 5U);
    ZEXPECT(tokens[2].text(content) == "1'000");
}

};  // ZEST_SUITE(Lexer)

ZEST_SUITE(HeaderNameLexing) {

/// The text of the first header-name token in `content`, or empty.
llvm::StringRef first_header_name(llvm::StringRef content) {
    Lexer lexer(content, dialect_of());
    while(true) {
        Token token = lexer.advance();
        if(token.is_eof()) {
            return "";
        }
        if(token.is_header_name()) {
            return token.text(content);
        }
    }
}

ZEST_CASE(HasIncludeArgument) {
    ZASSERT(first_header_name("#if __has_include(<vector>)") == "<vector>");
    ZASSERT(first_header_name(R"(#if __has_include("foo.h"))") == R"("foo.h")");
    ZASSERT(first_header_name("#if __has_include_next(<stdlib.h>)") == "<stdlib.h>");
}

ZEST_CASE(HasEmbedArgument) {
    ZASSERT(first_header_name(R"(#if __has_embed("data.bin"))") == R"("data.bin")");
}

ZEST_CASE(IncludeNextArgument) {
    ZASSERT(first_header_name("#include_next <stdlib.h>") == "<stdlib.h>");
}

ZEST_CASE(EmbedArgument) {
    ZASSERT(first_header_name(R"(#embed "data.bin")") == R"("data.bin")");
}

ZEST_CASE(HashImportArgument) {
    ZASSERT(first_header_name("#import <Foundation/Foundation.h>") == "<Foundation/Foundation.h>");
}

ZEST_CASE(MacroArgument) {
    // A macro filename argument stays an ordinary identifier.
    llvm::StringRef content = "#include HEADER";
    Lexer lexer(content, dialect_of());
    auto tokens = lex_all(lexer);

    ZASSERT(tokens.size() >= 3U);
    ZASSERT(first_header_name(content) == "");
    ZASSERT(tokens[2].is_identifier());
    ZASSERT(tokens[2].text(content) == "HEADER");
}

ZEST_CASE(CommentThenDirective) {
    // A retained leading comment must not consume the start-of-line state
    // the directive machinery keys on.
    llvm::StringRef content = "/* c */ #include <x>\nint y;\n";
    Lexer lexer(content, dialect_of(), {.keep_comments = true});

    auto comment = lexer.advance();
    ZASSERT(comment.kind == clang::tok::comment);

    auto hash = lexer.advance();
    ZASSERT(hash.kind == clang::tok::hash);
    ZASSERT(hash.is_at_start_of_line);

    auto keyword = lexer.advance();
    ZASSERT(keyword.is_pp_keyword);

    auto name = lexer.advance();
    ZASSERT(name.is_header_name());
    ZASSERT(name.text(content) == "<x>");
}

ZEST_CASE(CommentBeforeFilename) {
    llvm::StringRef content = "#include /* c */ <x>\n#if __has_include( /* d */ \"y\")\n";
    Lexer lexer(content, dialect_of(), {.keep_comments = true});
    std::vector<llvm::StringRef> names;
    for(const auto& token: lex_all(lexer)) {
        if(token.is_header_name()) {
            names.push_back(token.text(content));
        } else if(token.kind == clang::tok::comment) {
            ZEXPECT(!token.is_pp_keyword);
        }
    }
    ZASSERT(names.size() == 2U);
    ZEXPECT(names[0] == "<x>");
    ZEXPECT(names[1] == R"("y")");
}

ZEST_CASE(SplicedInclude) {
    // The token spelling legitimately contains the line splice; only the
    // trailing part is the written filename.
    ZASSERT(first_header_name("#include \\\n<foo.h>\nint x;").ends_with("<foo.h>"));
}

ZEST_CASE(EmptyInclude) {
    llvm::StringRef content = "#include \nint x;";
    Lexer lexer(content, dialect_of());
    auto tokens = lex_all(lexer);

    // No filename: the directive just ends; nothing is lexed as a header name.
    ZASSERT(first_header_name(content) == "");
    ZASSERT(tokens[2].kind == clang::tok::eod);
}

};  // ZEST_SUITE(HeaderNameLexing)

ZEST_SUITE(IncompleteInput) {

ZEST_CASE(UnterminatedHeaderName) {
    llvm::StringRef content = "#include <iost";
    Lexer lexer(content, dialect_of());
    auto tokens = lex_all(lexer);
    ZASSERT(tokens.size() >= 2U);
}

ZEST_CASE(UnterminatedString) {
    llvm::StringRef content = R"(const char* s = "abc)";
    Lexer lexer(content, dialect_of());
    auto tokens = lex_all(lexer);
    ZASSERT(tokens.size() >= 4U);
}

ZEST_CASE(UnterminatedComment) {
    llvm::StringRef content = "int x; /* abc";
    Lexer lexer(content, dialect_of(), {.keep_comments = true});
    auto tokens = lex_all(lexer);
    ZASSERT(tokens.size() == 4U);
    ZEXPECT(tokens.back().kind == clang::tok::comment);
    ZEXPECT(tokens.back().text(content) == "/* abc");
}

};  // ZEST_SUITE(IncompleteInput)

}  // namespace
}  // namespace clice::testing
