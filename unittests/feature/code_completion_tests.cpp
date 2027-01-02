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

    // Stringification `#param` detection.
    {
        std::string text = "#define STR(alpha, beta) foo(#al)";
        auto at = static_cast<std::uint32_t>(text.find("#al")) + 3;
        auto body = feature::macro_body_at(text, at, cpp);
        ZASSERT(body.has_value());
        ZEXPECT(body->stringizing);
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
}

ZEST_CASE(SynthesizesAndMapsOffsets) {
    const auto& cpp = dialect_of("main.cpp");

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
        ZEXPECT(synth_text.contains("__VA_ARGS__"));

        // The `.` right before `synth->offset` maps back to the original `.`.
        auto mapped = synth->map_range({synth->offset - 1, synth->offset});
        ZASSERT(mapped.has_value());
        ZEXPECT(mapped->begin == dot);
        ZEXPECT(mapped->end == dot + 1);
    }

    // Type-parameter heuristic vs comparison operators.
    {
        std::string text = "#define VEC(T, a, b) (a < b && b > 0); std::vector<T> v; v.";
        auto offset = static_cast<std::uint32_t>(text.size());
        auto macro = feature::macro_body_at(text, offset, cpp);
        ZASSERT(macro.has_value());
        CompilationInput input;
        auto synth = feature::synthesize_macro_body(input, text, offset, *macro, cpp);
        ZASSERT(synth.has_value());
        ZEXPECT(llvm::StringRef(synth->bytes).contains("typename T"));
        ZEXPECT(!llvm::StringRef(synth->bytes).contains("typename b"));
    }

    // Keyword parameters are filtered out of synthetic parameter lists.
    {
        std::string text = "#define KW(class, x) x";
        auto offset = static_cast<std::uint32_t>(text.size());
        auto macro = feature::macro_body_at(text, offset, cpp);
        ZASSERT(macro.has_value());
        CompilationInput input;
        auto synth = feature::synthesize_macro_body(input, text, offset, *macro, cpp);
        ZASSERT(synth.has_value());
        ZEXPECT(!llvm::StringRef(synth->bytes).contains("&& class"));
        ZEXPECT(llvm::StringRef(synth->bytes).contains("&& x"));
    }

    // Enum enclosing scope returns nullopt (known limitation).
    {
        std::string text = "enum E {\n#define IN_ENUM 1\n};";
        auto offset = static_cast<std::uint32_t>(text.find("1")) + 1;
        auto macro = feature::macro_body_at(text, offset, cpp);
        ZASSERT(macro.has_value());
        CompilationInput input;
        ZEXPECT(!feature::synthesize_macro_body(input, text, offset, *macro, cpp).has_value());
    }

    // Invocation detection respects `#undef`.
    {
        std::string invoked = "#define F(x) x.\nvoid g() { F(1); }";
        auto m1 =
            feature::macro_body_at(invoked, static_cast<std::uint32_t>(invoked.find('.')) + 1, cpp);
        ZASSERT(m1.has_value());
        CompilationInput input;
        ZEXPECT(feature::macro_invoked_after(invoked, *m1, input, cpp));

        std::string undefed = "#define F(x) x.\n#undef F\nvoid g() { F(1); }";
        auto m2 =
            feature::macro_body_at(undefed, static_cast<std::uint32_t>(undefed.find('.')) + 1, cpp);
        ZASSERT(m2.has_value());
        ZEXPECT(!feature::macro_invoked_after(undefed, *m2, input, cpp));
    }

    // Pathological inputs: deeply nested `#if` (> 64), stray `\`, extra `}`,
    // unclosed string literal never hang or crash.
    {
        std::string nested;
        for(int i = 0; i < 80; i += 1) {
            nested += "#if 1\n";
        }
        nested += "void f() {\n#define DEEP(x) x} \"unclosed \\";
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
