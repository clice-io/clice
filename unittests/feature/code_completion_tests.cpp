module clice;

import :command.search_config;
import :command.table;
import :compile.compilation;
import :feature.code_completion.cursor;
import :feature.code_completion.macro_body;
import :feature.code_completion;
import :support.json;
import :syntax.include_resolver;
import :syntax.lexer;
import :syntax.position;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.dir_cache;
import :vfs.file_system;
import :vfs.path;

namespace clice::testing {
namespace {

ZEST_SUITE(IncludeCompletion) {

/// Builtin headers not to include directly list last: no case's command searches clice's own.
ZEST_CASE(InternalBuiltinsLast) {
    llvm::StringRef text = "#include <amd";
    std::vector<std::uint32_t> lines = {0};
    PositionMap map(text, lines);
    auto completing = feature::completion_name(text, text.size(), dialect_of());
    SearchConfig config;
    config.dirs.push_back(
        {.path = Spelling::absolute(path::join(resource_dir(), "include")).str(), .driver = true});
    vfs::DirCache cache;
    vfs::Scope scope(cache);
    auto list = feature::include_completion(completing,
                                            text,
                                            map,
                                            PositionEncoding::UTF16,
                                            "",
                                            config,
                                            scope,
                                            at_most(NoLimit::Unlimited));
    ranges::sort(list.items, {}, [](const protocol::CompletionItem& item) {
        return std::tie(static_cast<const std::optional<std::string>&>(item.sort_text), item.label);
    });
    auto labels =
        ranges::to<std::vector>(list.items | views::transform(&protocol::CompletionItem::label));
    ZEXPECT(labels == std::vector<std::string>{"amdhsa_abi.h", "amdgpuintrin.h"});
}

};  // ZEST_SUITE(IncludeCompletion)

ZEST_SUITE(IncludeArgument) {

/// A pattern asking for quotes changes a header -isystem finds, never one
/// of the toolchain's own.
ZEST_CASE(ToolchainHeadersAngled) {
    TempDir tmp;
    tmp.touch("vendor/acme.h");
    tmp.touch("toolchain/limits.h");
    tmp.touch("src/main.cpp");

    SearchConfig config;
    config.dirs.push_back({tmp.path("vendor")});
    config.dirs.push_back({.path = tmp.path("toolchain"), .driver = true});

    feature::IncludeDelimiters delimiters;
    auto everything = kotatsu::GlobPattern::create("**");
    ZASSERT(everything);
    delimiters.quoted.push_back(std::move(*everything));

    vfs::DirCache cache;
    vfs::Scope scope(cache);
    IncludeNames names(config, Spelling::absolute(tmp.path("src/main.cpp")), scope);
    auto argument = [&](llvm::StringRef path) {
        return feature::include_argument(names,
                                         delimiters,
                                         CanonicalPath(Spelling::absolute(tmp.path(path))));
    };
    ZEXPECT(argument("vendor/acme.h") == std::optional<std::string>(R"("acme.h")"));
    ZEXPECT(argument("toolchain/limits.h") == std::optional<std::string>("<limits.h>"));
}

};  // ZEST_SUITE(IncludeArgument)

ZEST_SUITE(MacroBodyCompletion) {

ZEST_CASE(DetectsReplacementList) {
    const auto& cpp = dialect_of("main.cpp");

    // Function-like macro body vs name / parameter list.
    {
        std::string text = "#define debug(x, y) std::println(#x, x)";
        auto name_end = static_cast<std::uint32_t>(text.find('('));
        auto param_mid = static_cast<std::uint32_t>(text.find(", y"));
        auto body_at = static_cast<std::uint32_t>(text.find("println"));

        ZEXPECT(!feature::macro_body_at(text, name_end, cpp).has_value());
        ZEXPECT(!feature::macro_body_at(text, param_mid, cpp).has_value());

        auto body = feature::macro_body_at(text, body_at, cpp);
        ZASSERT(body.has_value());
        ZEXPECT(body->name == "debug");
        ZEXPECT(body->function_like);
        ZEXPECT(!body->variadic);
        ZEXPECT(!body->stringizing);
        ZEXPECT(body->params == std::vector<std::string>{"x", "y"});
        ZEXPECT(body->directive_begin == 0u);
    }

    // Space before `(` makes it an object-like macro.
    {
        std::string text = "#define OBJ (1 + std::)";
        auto at = static_cast<std::uint32_t>(text.find(')'));
        auto body = feature::macro_body_at(text, at, cpp);
        ZASSERT(body.has_value());
        ZEXPECT(body->name == "OBJ");
        ZEXPECT(!body->function_like);
        ZEXPECT(body->params.empty());
    }

    // Standard variadic vs GNU named variadic.
    {
        std::string text = "#define LOG(fmt, ...) fmt";
        auto body = feature::macro_body_at(text, static_cast<std::uint32_t>(text.size()), cpp);
        ZASSERT(body.has_value());
        ZEXPECT(body->params == std::vector<std::string>{"fmt"});
        ZEXPECT(body->variadic);
    }
    {
        std::string text = "#define LOG(fmt, args...) args";
        auto body = feature::macro_body_at(text, static_cast<std::uint32_t>(text.size()), cpp);
        ZASSERT(body.has_value());
        ZEXPECT(body->params == std::vector<std::string>{"fmt", "args"});
        ZEXPECT(!body->variadic);
    }

    // Multi-line continuation ending on an empty continuation line at EOF.
    {
        std::string text = "#define MULTI(x) \\\n    ";
        auto body = feature::macro_body_at(text, static_cast<std::uint32_t>(text.size()), cpp);
        ZASSERT(body.has_value());
        ZEXPECT(body->name == "MULTI");
        ZEXPECT(body->directive_begin == 0u);
    }

    // Next line past `#define` is not in the macro body.
    {
        std::string text = "#define FOO 1\nstd::";
        ZEXPECT(!feature::macro_body_at(text, static_cast<std::uint32_t>(text.size()), cpp)
                     .has_value());
    }

    // `#define` inside block comments and raw strings is ignored.
    {
        std::string comment = "/*\n#define FAKE std::\n*/";
        auto at = static_cast<std::uint32_t>(comment.find("::")) + 2;
        ZEXPECT(!feature::macro_body_at(comment, at, cpp).has_value());

        std::string raw = "const char* s = R\"(\n#define FAKE std::\n)\";";
        auto rat = static_cast<std::uint32_t>(raw.find("::")) + 2;
        ZEXPECT(!feature::macro_body_at(raw, rat, cpp).has_value());
    }

    // Stringification `#param` detection and comment/literal exclusions.
    {
        std::string text = "#define STR(alpha, beta) foo(#al)";
        auto at = static_cast<std::uint32_t>(text.find("#al")) + 3;
        auto body = feature::macro_body_at(text, at, cpp);
        ZASSERT(body.has_value());
        ZEXPECT(body->stringizing);

        std::string line_comment = "#define STR(alpha, beta) # // al";
        ZEXPECT(!feature::macro_body_at(line_comment,
                                        static_cast<std::uint32_t>(line_comment.size()),
                                        cpp)
                     .has_value());

        std::string block_comment = "#define STR(alpha, beta) # /* al */";
        ZEXPECT(!feature::macro_body_at(block_comment,
                                        static_cast<std::uint32_t>(block_comment.rfind("al")) + 2,
                                        cpp)
                     .has_value());

        std::string str_lit = R"(#define STR(alpha, beta) # "al")";
        ZEXPECT(!feature::macro_body_at(str_lit,
                                        static_cast<std::uint32_t>(str_lit.rfind("al")) + 2,
                                        cpp)
                     .has_value());

        std::string unclosed_lit = R"(#define STR(alpha, beta) # "al)";
        ZEXPECT(!feature::macro_body_at(unclosed_lit,
                                        static_cast<std::uint32_t>(unclosed_lit.size()),
                                        cpp)
                     .has_value());

        std::string nested_comment = "#define M(x) /*\n#define FAKE(y) io::\n*/";
        ZEXPECT(!feature::macro_body_at(nested_comment,
                                        static_cast<std::uint32_t>(nested_comment.find("::")) + 2,
                                        cpp)
                     .has_value());

        std::string nested_raw = "#define M(x) R\"(\n#define FAKE(y) io::\n)\"";
        ZEXPECT(!feature::macro_body_at(nested_raw,
                                        static_cast<std::uint32_t>(nested_raw.find("::")) + 2,
                                        cpp)
                     .has_value());
    }
}

ZEST_CASE(WrittenScopeAndAccessInsideMacro) {
    const auto& cpp = dialect_of("main.cpp");

    {
        std::string text = "#define FOO ::std::val";
        auto begin = static_cast<std::uint32_t>(text.find("val"));
        auto scope = feature::written_scope(text, begin, cpp);
        ZASSERT(scope.has_value());
        ZEXPECT(scope->global);
        ZEXPECT(scope->segments.size() == 1u);
        ZEXPECT(scope->segments[0] == "std");
    }

    {
        std::string text = "#define FOO(x) ::std::val";
        auto begin = static_cast<std::uint32_t>(text.find("val"));
        auto scope = feature::written_scope(text, begin, cpp);
        ZASSERT(scope.has_value());
        ZEXPECT(scope->global);
        ZEXPECT(scope->segments.size() == 1u);
        ZEXPECT(scope->segments[0] == "std");
    }

    {
        std::string text = "#define FOO(x) \\\n    std::";
        ZEXPECT(
            feature::follows_access_operator(text, static_cast<std::uint32_t>(text.size()), cpp));
    }

    {
        std::string text = "#define FOO.";
        ZEXPECT(
            !feature::follows_access_operator(text, static_cast<std::uint32_t>(text.size()), cpp));
    }

    // Ordinary code after a multi-line block comment containing `#define` keeps
    // normal access-operator and written-scope recognition.
    {
        std::string text = "/*\n#define FAKE */ s.";
        ZEXPECT(
            feature::follows_access_operator(text, static_cast<std::uint32_t>(text.size()), cpp));

        std::string scoped = "/*\n#define FAKE */ std::val";
        auto scope =
            feature::written_scope(scoped, static_cast<std::uint32_t>(scoped.find("val")), cpp);
        ZASSERT(scope.has_value());
        ZEXPECT(scope->segments.size() == 1u);
        ZEXPECT(scope->segments[0] == "std");
    }
}

ZEST_CASE(SynthesizesAndMapsOffsets) {
    const auto& cpp = dialect_of("main.cpp");
    const auto& c_dialect = dialect_of("plain.c");

    // Preserve UTF-8 BOM + preamble prefix verbatim, sanitize `#x`, `##`,
    // `__VA_OPT__`, and map `.` back to its exact original offset.
    {
        std::string text =
            "#include <a.h>\n#define M(x, ...) foo(#x, var_##x, "
            "__VA_OPT__(x), p.)";
        std::string raw = std::string(vfs::byte_order_mark) + text;
        auto dot = static_cast<std::uint32_t>(text.find("p.")) + 1;
        auto offset = dot + 1;
        auto macro = feature::macro_body_at(text, offset, cpp);
        ZASSERT(macro.has_value());

        CompilationInput input;
        auto synth = feature::synthesize_macro_body(input, raw, offset, *macro, cpp);
        ZASSERT(synth.has_value());
        ZEXPECT(llvm::StringRef(synth->bytes)
                    .starts_with(llvm::StringRef(raw).take_front(vfs::byte_order_mark.size() +
                                                                 macro->directive_begin)));
        auto synth_text = vfs::without_bom(synth->bytes);
        ZEXPECT(synth_text.contains(R"(foo("", var_x,)"));
        ZEXPECT(synth_text.contains("void __clice_macro() { "));

        // The `.` right before `synth->offset` maps back to the original `.`.
        auto mapped = synth->map_range({synth->offset - 1, synth->offset});
        ZASSERT(mapped.has_value());
        ZEXPECT(mapped->begin == dot);
        ZEXPECT(mapped->end == dot + 1);
    }

    // Active `#param|` at the cursor replaces `#` with ` + ` while preserving
    // the identifier prefix for Clang; earlier `#x` still becomes `""`.
    {
        std::string text = R"(#define S(x, y) "err: " #x, #y)";
        auto offset = static_cast<std::uint32_t>(text.find("#y")) + 2;
        auto macro = feature::macro_body_at(text, offset, cpp);
        ZASSERT(macro.has_value());
        ZEXPECT(macro->stringizing);
        CompilationInput input;
        auto synth = feature::synthesize_macro_body(input, text, offset, *macro, cpp);
        ZASSERT(synth.has_value());
        ZEXPECT(llvm::StringRef(synth->bytes).contains(R"("err: " "",  + y)"));
    }

    // Active `a ## b` operands on either side of `##` are skipped so
    // completion cannot corrupt pasted tokens; GNU `, ## __VA_ARGS__` stays
    // active.
    {
        std::string right = "#define GET() obj.get_ ## va";
        ZEXPECT(!feature::macro_body_at(right, static_cast<std::uint32_t>(right.size()), cpp)
                     .has_value());

        std::string left = "#define GET() obj.cap ## acity";
        ZEXPECT(!feature::macro_body_at(left, static_cast<std::uint32_t>(left.find("cap")) + 3, cpp)
                     .has_value());

        std::string gnu_va = "#define LOG(f, ...) p(f, ## __VA_)";
        auto va_body = feature::macro_body_at(gnu_va,
                                              static_cast<std::uint32_t>(gnu_va.find("__VA_")) + 5,
                                              cpp);
        ZASSERT(va_body.has_value());
    }

    // Unbalanced braces inside `#if 0` do not corrupt enclosing scopes after
    // `#endif`.
    {
        std::string text = "#if 0\nenum E {\n#endif\n#define STR(v) #v";
        auto offset = static_cast<std::uint32_t>(text.size());
        auto macro = feature::macro_body_at(text, offset, cpp);
        ZASSERT(macro.has_value());
        CompilationInput input;
        auto synth = feature::synthesize_macro_body(input, text, offset, *macro, cpp);
        ZASSERT(synth.has_value());
        ZEXPECT(llvm::StringRef(synth->bytes).contains("void __clice_macro() { "));
    }

    // Enclosing scope classification: extern "C" function -> Block, extern
    // "C++" / export block -> Namespace, alignas/attribute class -> Class,
    // trailing return enum/struct -> Block, template comparison -> Block.
    auto check_wrapper =
        [&](std::string text, llvm::StringRef expected_wrapper, const clang::LangOptions& dialect) {
            auto offset = static_cast<std::uint32_t>(text.find("BODY")) + 4;
            auto macro = feature::macro_body_at(text, offset, dialect);
            ZASSERT(macro.has_value());
            CompilationInput input;
            auto synth = feature::synthesize_macro_body(input, text, offset, *macro, dialect);
            ZASSERT(synth.has_value());
            auto tail = llvm::StringRef(synth->bytes).drop_front(macro->directive_begin);
            ZEXPECT(tail.starts_with(expected_wrapper));
        };

    check_wrapper("extern \"C\" void foo() {\n#define M(x) BODY\n}", "{ ", cpp);
    check_wrapper("extern \"C++\" {\n#define M(x) BODY\n}", "void __clice_macro() { ", cpp);
    check_wrapper("export {\n#define M(x) BODY\n}", "void __clice_macro() { ", cpp);
    check_wrapper("struct alignas(16) Foo {\n#define M() BODY\n};", "void __clice_macro() { ", cpp);
    check_wrapper("struct [[deprecated(\"old\")]] Foo {\n#define M() BODY\n};",
                  "void __clice_macro() { ",
                  cpp);
    check_wrapper("auto f() -> enum Kind {\n#define M() BODY\n}", "{ ", cpp);
    check_wrapper("auto g() -> struct Pair {\n#define M() BODY\n}", "{ ", cpp);
    check_wrapper("template <bool B = sizeof(int) < 8>\nvoid f() {\n#define M() BODY\n}",
                  "{ ",
                  cpp);
    check_wrapper("template <int N, bool B = N < 8>\nstruct S {\n#define M() BODY\n};",
                  "void __clice_macro() { ",
                  cpp);
    check_wrapper("template <int N, bool B = N < 8>\nclass S {\n#define M() BODY\n};",
                  "void __clice_macro() { ",
                  cpp);
    check_wrapper(
        "struct Base {};\nstruct S\n#if 1\n: Base\n#else\n: Base\n#endif\n{\n#define M() BODY\n};",
        "void __clice_macro() { ",
        cpp);

    // Top-level declarations are emitted bare; statement macros stay wrapped.
    check_wrapper("#define M() void Widget::reset() { BODY", " void Widget::reset() { ", cpp);
    check_wrapper("#define M() int Widget::operator+(int n) { BODY",
                  " int Widget::operator+(int n) { ",
                  cpp);
    check_wrapper("#define M() int Widget::operator()(int n) { BODY",
                  " int Widget::operator()(int n) { ",
                  cpp);
    check_wrapper("#define M() template <class T> struct Gen { void f() { BODY",
                  " template <class T> struct Gen { void f() { ",
                  cpp);
    check_wrapper("#define M() auto f() -> int { BODY", " auto f() -> int { ", cpp);
    check_wrapper("#define M() inline namespace ns { BODY", " inline namespace ns { ", cpp);
    check_wrapper("#define M() extern \"C\" int api() { BODY", " extern \"C\" int api() { ", cpp);
    check_wrapper("#define M(c, x) if(c) SCOPE(x) { BODY", "void __clice_macro() { ", cpp);

    // Enum and C struct/union enclosing scopes return nullopt (known
    // limitations).
    {
        std::string in_enum = "enum E {\n#define IN_ENUM 1\n};";
        auto m_enum =
            feature::macro_body_at(in_enum, static_cast<std::uint32_t>(in_enum.find("1")) + 1, cpp);
        ZASSERT(m_enum.has_value());
        CompilationInput input;
        ZEXPECT(!feature::synthesize_macro_body(input,
                                                in_enum,
                                                static_cast<std::uint32_t>(in_enum.find("1")) + 1,
                                                *m_enum,
                                                cpp)
                     .has_value());

        std::string in_c_struct = "struct S {\n#define IN_C_STRUCT 1\n};";
        auto at = static_cast<std::uint32_t>(in_c_struct.find("1")) + 1;
        auto m_c = feature::macro_body_at(in_c_struct, at, c_dialect);
        ZASSERT(m_c.has_value());
        ZEXPECT(
            !feature::synthesize_macro_body(input, in_c_struct, at, *m_c, c_dialect).has_value());
    }

    // Reference scan catches direct calls, indirect calls through earlier
    // macros, and calls after an inactive `#undef`, while skipping unused
    // macros.
    {
        CompilationInput input;
        std::string direct = "#define F(x) x.\nvoid g() { F(1); }";
        auto m1 =
            feature::macro_body_at(direct, static_cast<std::uint32_t>(direct.find('.')) + 1, cpp);
        ZASSERT(m1.has_value());
        ZEXPECT(feature::macro_referenced_elsewhere(direct, *m1, input, cpp));

        std::string indirect = "#define WRAP(s) READ(s)\n#define READ(x) x.\nvoid g() { WRAP(1); }";
        auto m2 = feature::macro_body_at(indirect,
                                         static_cast<std::uint32_t>(indirect.find('.')) + 1,
                                         cpp);
        ZASSERT(m2.has_value());
        ZEXPECT(feature::macro_referenced_elsewhere(indirect, *m2, input, cpp));

        std::string unused = "#define UNUSED(x) x.\nvoid g() {}";
        auto m3 =
            feature::macro_body_at(unused, static_cast<std::uint32_t>(unused.find('.')) + 1, cpp);
        ZASSERT(m3.has_value());
        ZEXPECT(!feature::macro_referenced_elsewhere(unused, *m3, input, cpp));
    }

    // Pathological inputs: deeply nested `#if` (> 64), stray `\`, extra `}`
    // never hang or crash.
    {
        std::string nested;
        for(int i = 0; i < 80; i += 1) {
            nested += "#if 1\n";
        }
        nested += "void f() {\n#define DEEP(x) x} \\";
        auto offset = static_cast<std::uint32_t>(nested.size());
        auto macro = feature::macro_body_at(nested, offset, cpp);
        ZASSERT(macro.has_value());
        CompilationInput input;
        auto synth = feature::synthesize_macro_body(input, nested, offset, *macro, cpp);
        ZASSERT(synth.has_value());
        ZEXPECT(synth->offset <= vfs::without_bom(synth->bytes).size());
    }
}

};  // ZEST_SUITE(MacroBodyCompletion)

}  // namespace
}  // namespace clice::testing
