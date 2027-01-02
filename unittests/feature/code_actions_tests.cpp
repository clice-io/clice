module clice;

import :command.search_config;
import :feature.code_actions;
import :feature.code_actions.action;
import :feature.code_completion;
import :syntax.dependency_graph;
import :syntax.lexer;
import :syntax.lexical_scan;
import :unittests.utils.index_query_tester;
import :unittests.utils.merge_unit;
import :unittests.utils.temp_dir;
import :unittests.utils.tester;
import :vfs.dir_cache;
import :vfs.disk_state;
import :vfs.file_table;
import :unittests.utils;

namespace clice::testing {

namespace {

ZEST_SUITE(resolve_actions, IndexQueryTester) {

/// A definition the index places in the host goes after the host's last
/// definition of a member with a body: one `= default` ends before its
/// `;`, which the index does not record.
ZEST_CASE(HostPlacement) {
    TempDir dir;
    auto file = [&](llvm::StringRef name) {
        return CanonicalPath(Spelling::absolute(dir.path(name))).str();
    };
    llvm::StringRef host_text = R"(#include "header.h"
void Shape::move() {}
Shape::~Shape() = default;
)";
    Tester host;
    host.kind = CompilationKind::Whole;
    host.add_file(file("header.h"), R"(
struct Shape {
    ~Shape();
    void draw();
    void move();
};
)");
    host.add_focus(file("host.cpp"), host_text);
    ZASSERT(host.compile());
    Fid host_id;
    merge_unit(project, *host.unit, host_id);
    ZASSERT(!static_cast<bool>(fs::write_file(file("host.cpp"), host_text)));
    project.file_table.disk.look_all();

    add_focus(file("header.h"), R"(
struct Shape {
    ~Shape();
    void §(draw)draw();
    void move();
};
)");
    ZASSERT(compile());
    auto opened = query();
    auto offset = point("draw");
    auto path = unit->file_path(unit->focus_file().file());
    auto host_path = file("host.cpp");
    SourceText host_source{host_text.str()};
    host_source.set_dialect(unit->lang_options());
    auto actions = feature::resolve_actions(
        feature::code_actions(*unit, {offset, offset}, {}),
        {},
        {
            .query = &opened,
            .file = project.file_table.intern(Spelling::absolute(path)),
            .path = path,
            .content = unit->focus_file().content(),
            .host = host_id,
            .other =
                [&](llvm::StringRef) {
                    return feature::OtherFile{.shown = host_path, .style_path = host_path};
                },
            .text_of = [&](Fid) { return &host_source; },
        });
    auto action = ranges::find_if(actions, [](const feature::ResolvedAction& action) {
        return action.title == "Define 'Shape::draw' in host.cpp";
    });
    ZASSERT(action != actions.end());
    ZASSERT(action->files.size() == 1u);
    ZASSERT(action->files[0].edits.size() == 1u);
    ZEXPECT(action->files[0].edits[0].range.begin == host_text.find("{}") + 2);
}

/// An edit of another file applies to the text that file holds now when it
/// is the text the edit was made for; the action goes when it is not.
ZEST_CASE(EditsElsewhere) {
    SourceText header(std::string("struct S {\n};\n"));
    SourceText focus(std::string("int x;\n"));
    auto convert = [&](std::uint64_t hash) {
        std::vector<feature::ResolvedAction> actions;
        actions.push_back(feature::ResolvedAction{
            .title = "declare",
            .kind = protocol::CodeActionKind::QuickFix,
            .files = {{.path = "/header.h",
                       .hash = hash,
                       .edits = {{{11, 11}, "    void f();\n"}}}},
        });
        return feature::to_protocol(std::move(actions),
                                    focus.positions(),
                                    PositionEncoding::UTF16,
                                    {},
                                    [&](llvm::StringRef) {
                                        return std::optional(feature::EditedFile{
                                            .document = {.uri = "file:///header.h"},
                                            .text = &header,
                                        });
                                    });
    };
    ZEXPECT(convert(header.hash()).size() == 1u);
    ZEXPECT(convert(header.hash() + 1).empty());
}

/// Excluding toolchain headers suppresses internal SDK/CRT headers such as
/// macOS `_types/_uint64_t.h` and MSVC `vcruntime.h` while keeping project
/// headers.
ZEST_CASE(ExcludeToolchainHeaders) {
    TempDir tmp;
    tmp.touch("include/my_types.h");
    tmp.touch("system/third_party.h");
    tmp.touch("toolchain/_types/_uint64_t.h");
    tmp.touch("toolchain/vcruntime.h");
    tmp.touch("src/main.cpp");

    SearchConfig config;
    config.dirs.push_back({tmp.path("include")});
    config.system_start_idx = 1;
    config.dirs.push_back({tmp.path("system")});
    config.dirs.push_back({.path = tmp.path("toolchain"), .driver = true});

    FileTable files;
    DependencyGraph graph;
    auto focus = files.intern(Spelling::absolute(tmp.path("src/main.cpp")));
    auto user_header = files.intern(Spelling::absolute(tmp.path("include/my_types.h")));
    auto system_header = files.intern(Spelling::absolute(tmp.path("system/third_party.h")));
    auto mac_internal = files.intern(Spelling::absolute(tmp.path("toolchain/_types/_uint64_t.h")));
    auto msvc_internal = files.intern(Spelling::absolute(tmp.path("toolchain/vcruntime.h")));

    feature::IncludeDelimiters delimiters;
    vfs::Scope scope(files.dirs);
    feature::IncludeArguments arguments(files, graph, focus, config, scope, delimiters);

    ZEXPECT(arguments.of(user_header, false) == std::optional<std::string>(R"("my_types.h")"));
    ZEXPECT(arguments.of(user_header, true) == std::optional<std::string>(R"("my_types.h")"));
    ZEXPECT(arguments.of(system_header, false) == std::optional<std::string>("<third_party.h>"));
    ZEXPECT(arguments.of(system_header, true) == std::optional<std::string>("<third_party.h>"));
    ZEXPECT(arguments.of(mac_internal, false) ==
            std::optional<std::string>("<_types/_uint64_t.h>"));
    ZEXPECT(!arguments.of(mac_internal, true).has_value());
    ZEXPECT(arguments.of(msvc_internal, false) == std::optional<std::string>("<vcruntime.h>"));
    ZEXPECT(!arguments.of(msvc_internal, true).has_value());
}

/// Toolchain-discovered `std` and `std.compat` modules reach unresolved names
/// even when absent from the dependency graph, and already-imported modules
/// neither duplicate imports nor fall back to redundant headers.
ZEST_CASE(StdModuleCandidates) {
    auto titles = [](const std::vector<feature::ResolvedAction>& actions) {
        return ranges::to<std::vector>(actions | views::transform(&feature::ResolvedAction::title));
    };

    auto resolve = [&](feature::UnresolvedNameRequest request,
                       llvm::ArrayRef<std::string> available_std) {
        std::vector<feature::CodeAction> actions;
        actions.push_back(feature::CodeAction{
            .kind = protocol::CodeActionKind::QuickFix,
            .index = std::move(request),
        });
        return feature::resolve_actions(
            std::move(actions),
            {},
            {
                .has_std_module =
                    [&](llvm::StringRef module) { return ranges::contains(available_std, module); },
            });
    };

    // Unqualified C type under `import std;`: offers toolchain `std.compat`
    // beside the portable standard header, and only the header without it.
    feature::UnresolvedNameRequest uint64_req{
        .scope = "",
        .name = "uint64_t",
        .standard_header = "<cstdint>",
        .standard_module = "std.compat",
        .importer = feature::Importer{.uses_modules = true, .imported = {"std"}},
    };
    ZEXPECT(titles(resolve(uint64_req, {"std", "std.compat"})) ==
            std::vector<std::string>{"Add import std.compat;", "Add #include <cstdint>"});
    ZEXPECT(titles(resolve(uint64_req, {"std"})) ==
            std::vector<std::string>{"Add #include <cstdint>"});

    // Unqualified C++ symbol when `std` is already imported: neither duplicates
    // `import std;` nor suggests `#include`. When the user explicitly qualified
    // `std::` and it still failed (e.g. a symbol omitted by `std`), suppress
    // `import std;` but still offer the portable header.
    feature::UnresolvedNameRequest vector_req{
        .scope = "std::",
        .name = "vector",
        .inferred_scope = true,
        .standard_header = "<vector>",
        .standard_module = "std",
        .importer = feature::Importer{.uses_modules = true, .imported = {"std"}},
    };
    ZEXPECT(resolve(vector_req, {"std", "std.compat"}).empty());
    vector_req.inferred_scope = false;
    ZEXPECT(titles(resolve(vector_req, {"std", "std.compat"})) ==
            std::vector<std::string>{"Add #include <vector>"});

    // Qualified `std::vector` in a module unit without `import std;`: discovers
    // toolchain `std` even with an empty dependency graph.
    vector_req.importer = feature::Importer{.uses_modules = true, .module = "demo"};
    ZEXPECT(titles(resolve(vector_req, {"std"})) == std::vector<std::string>{"Add import std;"});

    // Own module re-exporting a symbol (`target == module`) counts as reached.
    feature::Importer self{.uses_modules = true, .module = "w"};
    ZEXPECT(self.imports_reach("w"));
    feature::Importer partition{.uses_modules = true, .module = "w:part"};
    ZEXPECT(partition.imports_reach("w:part"));
    ZEXPECT(!partition.imports_reach("w"));
}

/// Implicit `std::align_val_t` (invalid SourceLocation), function templates in
/// type/template position (`std::size`), non-identifier `::` qualifiers
/// (`Box<int>::uint64_t`, `Box<Box<int>>::uint64_t`, `decltype(p)::uint64_t`),
/// global `::vector`, and global `::` after `if (...)` / `template<...>`
/// never crash or drop valid fixes.
ZEST_CASE(VisibleInStdGuards) {
    TempDir dir;
    auto file = [&](llvm::StringRef name) {
        return CanonicalPath(Spelling::absolute(dir.path(name))).str();
    };
    add_file(file("iterator"), R"(
#pragma once
namespace std {
template <class T>
unsigned long size(const T&);
template <class T>
class vector {};
using uint64_t = unsigned long;
}
)");
    add_focus(file("main.cpp"), R"(
#include "iterator"

template <class T>
struct Box {};

template <class T>
::§(tmpl_u64)uint64_t templ_fn(T);

void f(bool b) {
    int* p = new int;
    §(align)align_val_t a;
    §(size_type)size n;
    §(size_tmpl)size<int> buf;
    Box<int>::§(box_u64)uint64_t x;
    Box<Box<int>>::§(nested_u64)uint64_t y;
    decltype(p)::§(decltype_u64)uint64_t d;
    ::§(global_vec)vector<int> z;
    if(b)
        ::§(if_pf)printf("x");
}
)");
    ZASSERT(compile());

    auto titles_at = [&](llvm::StringRef marker) {
        auto offset = point(marker);
        auto actions = feature::resolve_actions(
            feature::code_actions(*unit, {offset, offset}, {protocol::CodeActionKind::QuickFix}),
            {protocol::CodeActionKind::QuickFix},
            {
                .path = unit->file_path(unit->focus_file().file()),
                .content = unit->focus_file().content(),
            });
        return ranges::to<std::vector>(actions | views::transform(&feature::ResolvedAction::title));
    };

    auto align_titles = titles_at("align");
    ZEXPECT(!ranges::contains(align_titles, "Change 'align_val_t' to 'std::align_val_t'"));
    ZEXPECT(!ranges::contains(align_titles, "Add 'using std::align_val_t;'"));

    auto size_titles = titles_at("size_type");
    ZEXPECT(!ranges::contains(size_titles, "Change 'size' to 'std::size'"));

    auto size_tmpl_titles = titles_at("size_tmpl");
    ZEXPECT(!ranges::contains(size_tmpl_titles, "Change 'size' to 'std::size'"));

    auto box_titles = titles_at("box_u64");
    ZEXPECT(!ranges::contains(box_titles, "Change 'uint64_t' to 'std::uint64_t'"));
    ZEXPECT(!ranges::contains(box_titles, "Add #include <cstdint>"));

    auto nested_titles = titles_at("nested_u64");
    ZEXPECT(!ranges::contains(nested_titles, "Change 'uint64_t' to 'std::uint64_t'"));
    ZEXPECT(!ranges::contains(nested_titles, "Add #include <cstdint>"));

    auto decltype_titles = titles_at("decltype_u64");
    ZEXPECT(!ranges::contains(decltype_titles, "Change 'uint64_t' to 'std::uint64_t'"));
    ZEXPECT(!ranges::contains(decltype_titles, "Add #include <cstdint>"));

    auto global_vec_titles = titles_at("global_vec");
    ZEXPECT(!ranges::contains(global_vec_titles, "Change 'vector' to 'std::vector'"));
    ZEXPECT(!ranges::contains(global_vec_titles, "Add #include <vector>"));

    auto if_pf_titles = titles_at("if_pf");
    ZEXPECT(ranges::contains(if_pf_titles, "Add #include <cstdio>"));

    auto tmpl_u64_titles = titles_at("tmpl_u64");
    ZEXPECT(ranges::contains(tmpl_u64_titles, "Add #include <cstdint>"));
}

/// End-to-end `add_include` + `resolve_actions` skips internal toolchain
/// headers for standard symbols (`_types/_uint64_t.h`) while preserving
/// third-party libraries under driver search directories (`acme/optional.hpp`).
ZEST_CASE(ScopedToolchainAndStandardIndex) {
    TempDir dir;
    auto file = [&](llvm::StringRef name) {
        return CanonicalPath(Spelling::absolute(dir.path(name))).str();
    };
    llvm::StringRef u64_hdr = "typedef unsigned long uint64_t;\n";
    llvm::StringRef std_opt_hdr =
        "namespace std { inline namespace __1 { template <class T> struct optional {}; } }\n";
    llvm::StringRef exp_opt_hdr =
        "namespace std::experimental { template <class T> struct optional {}; }\n";
    llvm::StringRef acme_hdr = "namespace acme { template <class T> struct optional {}; }\n";
    dir.touch("toolchain/_types/_uint64_t.h", u64_hdr);
    dir.touch("toolchain/__optional", std_opt_hdr);
    dir.touch("toolchain/experimental/optional", exp_opt_hdr);
    dir.touch("toolchain/acme/optional.hpp", acme_hdr);

    Tester indexed;
    indexed.kind = CompilationKind::Whole;
    indexed.add_file(file("toolchain/_types/_uint64_t.h"), u64_hdr);
    indexed.add_file(file("toolchain/__optional"), std_opt_hdr);
    indexed.add_file(file("toolchain/experimental/optional"), exp_opt_hdr);
    indexed.add_file(file("toolchain/acme/optional.hpp"), acme_hdr);
    indexed.add_focus(file("indexed.cpp"), R"(
#include "toolchain/_types/_uint64_t.h"
#include "toolchain/__optional"
#include "toolchain/experimental/optional"
#include "toolchain/acme/optional.hpp"
uint64_t a;
std::optional<int> s;
std::experimental::optional<int> e;
acme::optional<int> b;
)");
    ZASSERT(indexed.compile());
    Fid indexed_id;
    merge_unit(project, *indexed.unit, indexed_id);
    project.file_table.disk.look_all();

    SearchConfig search;
    search.dirs.push_back({dir.path("include")});
    search.system_start_idx = 1;
    search.dirs.push_back({.path = dir.path("toolchain"), .driver = true});
    feature::IncludeDelimiters delimiters;
    DependencyGraph graph;
    vfs::Scope scope(project.file_table.dirs);

    add_focus(file("use.cpp"), R"(
namespace acme {}
namespace std::experimental {}
using namespace acme;
using namespace std::experimental;
§(u64)uint64_t a;
§(opt)optional<int> b;
)");
    ZASSERT(compile());
    auto opened = query();
    auto focus_path = unit->file_path(unit->focus_file().file());
    auto focus_id = project.file_table.intern(Spelling::absolute(focus_path));
    feature::IncludeArguments arguments(project.file_table,
                                        graph,
                                        focus_id,
                                        search,
                                        scope,
                                        delimiters);

    auto titles_at = [&](llvm::StringRef marker) {
        auto offset = point(marker);
        auto actions = feature::resolve_actions(
            feature::code_actions(*unit, {offset, offset}, {protocol::CodeActionKind::QuickFix}),
            {protocol::CodeActionKind::QuickFix},
            {
                .query = &opened,
                .graph = &graph,
                .file = focus_id,
                .path = focus_path,
                .content = unit->focus_file().content(),
                .include_argument =
                    [&](Fid header, bool exclude_toolchain) {
                        return arguments.of(header, exclude_toolchain);
                    },
            });
        return ranges::to<std::vector>(actions | views::transform(&feature::ResolvedAction::title));
    };

    auto u64_titles = titles_at("u64");
    ZEXPECT(ranges::contains(u64_titles, "Add #include <cstdint>"));
    ZEXPECT(!ranges::contains(u64_titles, "Add #include <_types/_uint64_t.h>"));

    auto opt_titles = titles_at("opt");
    ZEXPECT(ranges::contains(opt_titles, "Add #include <optional>"));
    ZEXPECT(!ranges::contains(opt_titles, "Add #include <__optional>"));
    ZEXPECT(ranges::contains(opt_titles, "Add #include <experimental/optional>"));
    ZEXPECT(ranges::contains(opt_titles, "Add #include <acme/optional.hpp>"));
}

};  // ZEST_SUITE(resolve_actions)

/// The blocks a text writes, each as its names joined, with `export` when
/// it is exported; nullopt when they cannot be read.
std::optional<std::vector<std::string>> blocks_of(llvm::StringRef content) {
    auto lexical = lexical_scan(content, dialect_of());
    auto blocks = feature::action::namespace_blocks(content, lexical);
    if(!blocks) {
        return std::nullopt;
    }
    std::vector<std::string> found;
    for(const auto& block: *blocks) {
        found.push_back((block.exported ? "export " : "") + llvm::join(block.names, "::"));
    }
    return found;
}

ZEST_SUITE(namespace_blocks) {

/// Nested blocks count by their names from file scope; inline and unnamed
/// ones, and what they hold, do not, nor does an alias or a class.
ZEST_CASE(Forms) {
    auto found = blocks_of(R"(
namespace a::b {
}
namespace c {
namespace d {
}
}
export namespace e {
}
export {
namespace f {
}
}
inline namespace g {
namespace h {
}
}
namespace {
namespace k {
}
}
namespace i = c;
struct S {
};
)");
    ZASSERT(found);
    ZEXPECT(*found == std::vector<std::string>{"a::b", "c::d", "c", "export e", "export f"});
}

/// Braces a conditional holds may balance otherwise when it is taken: no
/// block is read. An include guard is no such conditional.
ZEST_CASE(Conditionals) {
    ZEXPECT(!blocks_of(R"(
#if X
namespace a {
#else
namespace b {
#endif
}
)"));
    auto guarded = blocks_of(R"(#ifndef GUARD
#define GUARD
namespace a {
}
#endif
)");
    ZASSERT(guarded);
    ZEXPECT(*guarded == std::vector<std::string>{"a"});
}

/// A block left open leaves the file's braces unbalanced: none is read.
ZEST_CASE(Unbalanced) {
    ZEXPECT(!blocks_of("namespace a {\nnamespace b {\n}\n"));
}

};  // ZEST_SUITE(namespace_blocks)

ZEST_SUITE(before_brace) {

ZEST_CASE(OwnLine) {
    llvm::StringRef content = "namespace a {\nint x;\n}\n";
    auto edit = feature::action::before_brace(content, content.rfind('}'), "\nint y;\n");
    ZEXPECT(edit.range.begin == content.rfind('}'));
    ZEXPECT(edit.text == "\nint y;\n");
}

ZEST_CASE(SharedLine) {
    llvm::StringRef content = "namespace a { int x; }\n";
    auto edit = feature::action::before_brace(content, content.rfind('}'), "\nint y;\n");
    ZEXPECT(edit.range.begin == content.rfind('}'));
    ZEXPECT(edit.text == "\n\nint y;\n");
}

};  // ZEST_SUITE(before_brace)

}  // namespace

}  // namespace clice::testing
