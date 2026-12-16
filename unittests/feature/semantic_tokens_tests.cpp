module clice;

import :feature.semantic_tokens.stream;
import :feature.semantic_tokens;
import :syntax.lexer;
import :syntax.source_text;
import :unittests.utils.index_entries_tester;
import :unittests.utils;

namespace clice::testing {

namespace {

ZEST_SUITE(semantic_tokens, IndexEntriesTester) {

/// The preprocessor records every import form the AST holds, a named import, an
/// export-import and a partition import named through its module; no answer
/// lists them.
ZEST_CASE(ImportsMatchAST) {
    add_files("main.cppm", R"(
#[a.cppm]
export module a;
export int va = 1;

#[b.cppm]
export module b;
export int vb = 1;

#[part.cppm]
export module foo:part;
export int vp = 1;

#[main.cppm]
export module foo;
import a;
export import b;
import :part;
)");
    ZASSERT(compile_with_modules());

    auto& imports = unit->directives()[unit->focus_file().file()].imports;
    ZASSERT(imports.size() == 3U);
    ZASSERT(imports[0].name == "a");
    ZASSERT(imports[1].name == "b");
    ZASSERT(imports[2].name == "foo:part");

    std::size_t ast_imports = 0;
    auto count = [&](const clang::Decl* decl, auto& self) -> void {
        if(llvm::isa<clang::ImportDecl>(decl)) {
            ast_imports += 1;
        }
        if(auto* context = llvm::dyn_cast<clang::DeclContext>(decl)) {
            for(auto* child: context->decls()) {
                self(child, self);
            }
        }
    };
    for(auto* decl: unit->context().getTranslationUnitDecl()->decls()) {
        count(decl, count);
    }
    ZASSERT(ast_imports == 3U);
}

/// The tokens the index computes for the compiled unit equal, modifiers included,
/// the AST's restricted to what the index records, a stream no answer shows;
/// both under the Tester's C++20.
void expect_tokens_match_ast(llvm::StringRef filename = "main.cpp",
                             llvm::StringRef standard = "c++20",
                             RawDialectOptions dialect_options = {}) {
    auto& source = unit->focus_file().text();
    auto ast =
        feature::semantic_token_stream(source, feature::semantic_token_facts(*unit, {}, true), {});
    SourceText served(source.text(), dialect_of(filename, std::nullopt, standard, dialect_options));
    auto from_index = feature::semantic_tokens(served, entries, resolver(), {});

    ZASSERT(from_index.size() == ast.size());
    for(std::size_t i = 0; i < ast.size(); i += 1) {
        ZASSERT(from_index[i].range.begin == ast[i].range.begin);
        ZASSERT(from_index[i].range.end == ast[i].range.end);
        ZASSERT(from_index[i].kind == ast[i].kind);
        ZASSERT(from_index[i].modifiers == ast[i].modifiers);
    }
}

ZEST_CASE(ReflectionTokensMatchAST) {
    add_focus("main.cpp", R"cpp(
struct §(decl)Record {};
template<class T> constexpr auto reflected = ^^T;
static_assert(reflected<Record> == §(reflect)⟦^^⟧§(ref)Record);
constexpr auto info = ^^Record;
using Selected = §(open)⟦[:⟧::info§(close)⟦:]⟧;
)cpp");
    prepare("-std=c++26");
    params.input.arguments.push_back("-freflection");
    ZASSERT(try_compile());
    ZASSERT(!unit->context().getDiagnostics().hasErrorOccurred());
    extract_entries();
    expect_tokens_match_ast("main.cpp", "c++26", {.reflection = true});
    auto decl = ranges::find_if(entries.decls, [&](const auto& entry) {
        return entry.range.begin == point("decl");
    });
    ZASSERT(decl != entries.decls.end());
    ZEXPECT(ranges::any_of(entries.occurrences, [&](const auto& occurrence) {
        return occurrence.range.begin == point("ref") && occurrence.target == decl->symbol;
    }));
    auto tokens = feature::semantic_tokens(*unit, {});
    for(auto expected: {range("reflect"), range("open"), range("close")}) {
        ZEXPECT(ranges::any_of(tokens, [&](const feature::SemanticToken& token) {
            return token.range == expected && token.kind == SemanticTokenKind::Operator;
        }));
    }
}

ZEST_CASE(TokensMatchAST) {
    add_focus("main.cpp", R"cpp(
// a line comment
#define VALUE 1

struct Point {
    int x;
    int y;
    int sum();
    Point operator+(Point other);
    ~Point();
};

int Point::sum() {
    return x + y + VALUE;
}

Point::~Point() {}

int total(Point point, int base) {
    const char* label = "sum";
    char letter = 's';
    if(base > 0) {
        return point.sum() + base;
    }
    return 0;
}
)cpp");
    ZASSERT(compile());
    extract_entries();
    expect_tokens_match_ast();
}

ZEST_CASE(OverrideTokensMatchAST) {
    // `override` and `final` lead to the methods they override without
    // spelling them; a class's `final` leads nowhere.
    add_focus("main.cpp", R"cpp(
struct Base {
    virtual void draw();
    virtual void paint();
};

struct Derived final : Base {
    void draw() override;
    void paint() final;
};
)cpp");
    ZASSERT(compile());
    extract_entries();
    expect_tokens_match_ast();
}

ZEST_CASE(ModuleTokensMatchAST) {
    add_focus("main.cpp", R"cpp(
export module demo.core;

export int exported_value = 1;
)cpp");
    ZASSERT(compile());
    extract_entries();
    expect_tokens_match_ast();
}

ZEST_CASE(ModuleKeywordsMatchAST) {
    // The contextual `module` and `import` are keywords only where they
    // open a declaration or an import; variables of those names stay
    // variables.
    add_files("main.cppm", R"(
#[dep.cppm]
export module dep;
export int value = 1;

#[main.cppm]
module;
export module demo.core;
import dep;
export import dep;
int use() {
    int module = value;
    int import = value;
module = 2;
import;
    return module + import;
}
module :private;
)");
    ZASSERT(compile_with_modules());
    extract_entries();
    expect_tokens_match_ast();
}

ZEST_CASE(AttributeTokensMatchAST) {
    add_focus("main.cpp", R"cpp(
struct __attribute__((capability("mutex"))) Mutex {};

void release_int(int* p);

constexpr int kLimit = 4;

struct [[gnu::packed]] Box {
    Mutex mu;
    int value __attribute__((guarded_by(mu))) = 0;
    int* [[clang::annotate_type("tag", kLimit)]] tagged;
};

[[using gnu: hot, noinline]] void run() {
    int local __attribute__((cleanup(release_int))) = 0;
    (void)local;
}
)cpp");
    ZASSERT(compile());
    extract_entries();
    expect_tokens_match_ast();
    auto tokens = feature::semantic_tokens(*unit, {});
    auto text = unit->focus_file().text().text();
    auto count = [&](llvm::StringRef needle, SemanticTokenKind kind) {
        return ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
            return t.kind == kind && text.slice(t.range.begin, t.range.end) == needle;
        });
    };
    ZEXPECT(count("gnu", SemanticTokenKind::Namespace) == 2);
    ZEXPECT(count("packed", SemanticTokenKind::Attribute) == 1);
    ZEXPECT(count("mu", SemanticTokenKind::Field) == 2);
    ZEXPECT(count("kLimit", SemanticTokenKind::Variable) == 2);
    ZEXPECT(count("release_int", SemanticTokenKind::Function) == 2);
}

ZEST_CASE(CountedByTokensMatchAST) {
    add_focus("main.c", R"c(
struct Buffer {
    int len;
    int* __attribute__((counted_by(len))) data;
};
)c");
    ZASSERT(compile("-std=gnu11"));
    extract_entries();
    expect_tokens_match_ast("main.c", "gnu11");
    auto tokens = feature::semantic_tokens(*unit, {});
    auto text = unit->focus_file().text().text();
    auto len_fields = ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Field &&
               text.slice(t.range.begin, t.range.end) == "len";
    });
    ZEXPECT(len_fields == 2);
}

ZEST_CASE(DeclSpecTokensMatchAST) {
    add_focus("main.cpp", R"cpp(
struct __declspec(align(16)) Aligned {
    int x;
};

__declspec(noinline) void exported();
)cpp");
    prepare();
    params.input.arguments.push_back("-fdeclspec");
    ZASSERT(try_compile());
    extract_entries();
    expect_tokens_match_ast("main.cpp", "c++20", {.declspec = true});
    auto tokens = feature::semantic_tokens(*unit, {});
    auto text = unit->focus_file().text().text();
    auto has = [&](llvm::StringRef needle, SemanticTokenKind kind) {
        return ranges::any_of(tokens, [&](const feature::SemanticToken& t) {
            return t.kind == kind && text.slice(t.range.begin, t.range.end) == needle;
        });
    };
    ZEXPECT(has("__declspec", SemanticTokenKind::Keyword));
    ZEXPECT(has("align", SemanticTokenKind::Attribute));
    ZEXPECT(has("noinline", SemanticTokenKind::Attribute));
}

ZEST_CASE(ObjCTrailingCommentAfterDoubleBracket) {
    SourceText source("void f() { [[ /* receiver */", dialect_of("main.mm"));
    feature::TokenFacts facts;
    auto tokens = feature::semantic_token_stream(source, facts, {});
    ZEXPECT(!tokens.empty());
}

ZEST_CASE(ObjCAttributePackExpansion) {
    SourceText source("[[nodiscard...]] void f();", dialect_of("main.mm"));
    feature::TokenFacts facts;
    auto tokens = feature::semantic_token_stream(source, facts, {});
    auto text = source.text();
    auto has_attr = ranges::any_of(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Attribute &&
               text.slice(t.range.begin, t.range.end) == "nodiscard";
    });
    ZEXPECT(has_attr);
}

ZEST_CASE(DeclSpecMacroFollowsDialect) {
    add_focus("main.cpp", R"cpp(
#define __declspec __declspec
__declspec(noinline) void f();
)cpp");
    prepare();
    params.input.arguments.push_back("-fdeclspec");
    ZASSERT(try_compile());
    extract_entries();
    expect_tokens_match_ast("main.cpp", "c++20", {.declspec = true});
    auto tokens = feature::semantic_tokens(*unit, {});
    auto text = unit->focus_file().text().text();
    auto declspec_kw = ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Keyword &&
               text.slice(t.range.begin, t.range.end) == "__declspec";
    });
    auto declspec_macros = ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Macro &&
               text.slice(t.range.begin, t.range.end) == "__declspec";
    });
    auto noinline_attr = ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Attribute &&
               text.slice(t.range.begin, t.range.end) == "noinline";
    });
    ZEXPECT(declspec_kw == 2);
    ZEXPECT(declspec_macros == 1);
    ZEXPECT(noinline_attr == 1);
}

ZEST_CASE(DeclSpecShimWithoutFlagStaysMacro) {
    add_focus("main.cpp", R"cpp(
#define __declspec(x)
__declspec(noinline) void f();
)cpp");
    prepare();
    params.input.arguments.push_back("-fno-declspec");
    ZASSERT(try_compile());
    auto tokens = feature::semantic_tokens(*unit, {});
    auto text = unit->focus_file().text().text();
    auto declspec_macros = ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Macro &&
               text.slice(t.range.begin, t.range.end) == "__declspec";
    });
    ZEXPECT(declspec_macros == 2);
}

ZEST_CASE(MacroInsideAttributeList) {
    add_focus("main.cpp", R"cpp(
#define MY_NS gnu
struct [[MY_NS::packed]] S {};
)cpp");
    ZASSERT(compile());
    extract_entries();
    expect_tokens_match_ast();
    auto tokens = feature::semantic_tokens(*unit, {});
    auto text = unit->focus_file().text().text();
    auto macro_ns = ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Macro &&
               text.slice(t.range.begin, t.range.end) == "MY_NS";
    });
    auto packed_attr = ranges::count_if(tokens, [&](const feature::SemanticToken& t) {
        return t.kind == SemanticTokenKind::Attribute &&
               text.slice(t.range.begin, t.range.end) == "packed";
    });
    ZEXPECT(macro_ns == 2);
    ZEXPECT(packed_attr == 1);
}

};  // ZEST_SUITE(semantic_tokens)

}  // namespace

}  // namespace clice::testing
