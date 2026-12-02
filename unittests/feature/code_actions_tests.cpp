module clice;

import :feature.code_actions;
import :feature.code_actions.action;
import :syntax.lexer;
import :syntax.lexical_scan;
import :unittests.utils.index_query_tester;
import :unittests.utils.merge_unit;
import :unittests.utils.temp_dir;
import :unittests.utils.tester;
import :vfs.disk_state;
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
        feature::code_actions(*unit, {offset, offset}),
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
            .text = [&](llvm::StringRef) { return &host_source; },
        });
    auto action = ranges::find_if(actions, [](const feature::ResolvedAction& action) {
        return action.title == "Define 'Shape::draw' in host.cpp";
    });
    ZASSERT(action != actions.end());
    ZASSERT(action->changes.size() == 1u);
    ZASSERT(action->changes[0].edits.size() == 1u);
    ZEXPECT(action->changes[0].edits[0].begin.line == 1u);
    ZEXPECT(action->changes[0].edits[0].begin.column == 21u);
}

/// An edit of another file is placed in the text that file holds now when
/// it is the text the compile read; the action goes when it is not.
ZEST_CASE(EditsElsewhere) {
    SourceText header(std::string("struct S {\n};\n"));
    auto action = [&](std::uint64_t hash) {
        return feature::CodeAction{
            .title = "declare",
            .kind = protocol::CodeActionKind::QuickFix,
            .elsewhere = {{.path = "/header.h",
                           .hash = hash,
                           .edits = {{{11, 11}, "    void f();\n"}}}},
        };
    };
    auto resolve = [&](std::uint64_t hash) {
        std::vector<feature::CodeAction> actions;
        actions.push_back(action(hash));
        return feature::resolve_actions(std::move(actions),
                                        {},
                                        {
                                            .text = [&](llvm::StringRef) { return &header; },
                                        });
    };
    auto placed = resolve(header.hash());
    ZASSERT(placed.size() == 1u);
    ZASSERT(placed.front().changes.size() == 1u);
    ZEXPECT(placed.front().changes.front().edits.front().begin.line == 1u);
    ZEXPECT(resolve(header.hash() + 1).empty());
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

/// A block's attributes, before or after its name, leave it its name.
ZEST_CASE(Attributes) {
    auto found = blocks_of(R"(
namespace [[gnu::visibility("default")]] m {
}
namespace n __attribute__((visibility("default"))) {
}
)");
    ZASSERT(found);
    ZEXPECT(*found == std::vector<std::string>{"m", "n"});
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

/// A head a conditional writes part of, its name or its `export`, is no
/// block's: another configuration reads another one.
ZEST_CASE(ConditionalHeads) {
    auto named = blocks_of(R"(
namespace a
#if X
::b
#endif
{
}
)");
    ZASSERT(named);
    ZEXPECT(named->empty());
    auto exported = blocks_of(R"(
#if X
export
#endif
namespace c {
}
)");
    ZASSERT(exported);
    ZEXPECT(exported->empty());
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
