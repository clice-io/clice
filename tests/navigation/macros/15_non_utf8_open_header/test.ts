import * as fs from "node:fs";
import * as path from "node:path";
import { expect } from "vitest";
import { test } from "@clice/tools/testing";

const GB18030_COMMENT = Buffer.from([0xd6, 0xd0, 0xce, 0xc4, 0xd7, 0xa2, 0xca, 0xcd]); // 中文注释
const GB18030_TRAILING = Buffer.from([
    0xd0, 0xd0, 0xce, 0xb2, 0xd6, 0xd0, 0xce, 0xc4, 0xd7, 0xa2, 0xca, 0xcd,
]); // 行尾中文注释
const GB18030_GREETING = Buffer.from([0xd6, 0xd0, 0xce, 0xc4]); // 中文
const GB18030_SHORT = Buffer.from([0xd6, 0xd0]); // 中

const LEGACY_UTF8 = [
    "// 中文注释",
    "",
    "#define SAMPLE_MACRO 42",
    "#define TRAILING_COMMENT 7 // 行尾中文注释",
    '#define GREETING "中文"',
    "#define ADD(a, b) ((a) + (b))",
    "",
    "#ifdef ALT_BRANCH",
    "#define BRANCH_MACRO 2",
    "#else",
    "#define BRANCH_MACRO 1",
    "#endif",
    "",
    "enum { FLAG_A = 1 };",
    "/* 中 */ enum { FLAG_B = 2 };",
    "struct { int anon_field; } anon_obj;",
    "inline auto lam = [](int v) { return v; };",
    "void take_lam(decltype(lam));",
    "int legacy_func();",
    "",
].join("\n");

const LEGACY_GB18030 = Buffer.concat([
    Buffer.from("// "),
    GB18030_COMMENT,
    Buffer.from("\n\n#define SAMPLE_MACRO 42\n#define TRAILING_COMMENT 7 // "),
    GB18030_TRAILING,
    Buffer.from('\n#define GREETING "'),
    GB18030_GREETING,
    Buffer.from(
        '"\n#define ADD(a, b) ((a) + (b))\n\n#ifdef ALT_BRANCH\n#define BRANCH_MACRO 2\n#else\n#define BRANCH_MACRO 1\n#endif\n\nenum { FLAG_A = 1 };\n/* ',
    ),
    GB18030_SHORT,
    Buffer.from(
        " */ enum { FLAG_B = 2 };\nstruct { int anon_field; } anon_obj;\ninline auto lam = [](int v) { return v; };\nvoid take_lam(decltype(lam));\nint legacy_func();\n",
    ),
]);

// A GB18030 header on disk whose editor buffer arrives over LSP as UTF-8:
// non-ASCII comments shift byte offsets between disk and open buffer, and
// non-ASCII string literals differ in raw bytes. Navigation for macros and
// location-keyed anonymous entities (unnamed enums, unnamed structs, lambdas)
// must stay consistent whether the header is closed, opened before compiling,
// open and compiled, reclosed, or re-saved as UTF-8.
test(async (t) => {
    fs.writeFileSync(path.join(t.root, "legacy.h"), LEGACY_GB18030);

    const s = await t.start();
    await s.indexed();
    s.open("consumer.cpp");
    s.open("alt.cpp");

    // 1. Header closed: disk GB18030 index answers macros and anonymous decls.
    await t.show("closed", {
        sample: s.definition(t.marker("sample")),
        add: s.definition(t.marker("add")),
        branch: s.definition(t.marker("branch")),
        alt_branch: s.definition(t.marker("alt_branch")),
        flag_a: s.definition(t.marker("flag_a")),
        anon_field: s.definition(t.marker("anon_field")),
        take_lam: s.definition(t.marker("take_lam")),
        func: s.definition(t.marker("func")),
        references: s.references(t.marker("sample")),
    });
    const closedTrailing = await s.definition(t.marker("trailing"));
    const closedGreeting = await s.definition(t.marker("greeting"));

    // 2. Header opened as UTF-8 buffer without a prior pull request on it:
    // definition compiles the candidate open header on demand instead of empty.
    s.open("legacy.h", { text: LEGACY_UTF8, pull: false });
    await t.show("open before compile", {
        sample: s.definition(t.marker("sample")),
        trailing: s.definition(t.marker("trailing")),
        greeting: s.definition(t.marker("greeting")),
        flag_a: s.definition(t.marker("flag_a")),
        flag_b: s.definition(t.marker("flag_b")),
        anon_field: s.definition(t.marker("anon_field")),
        take_lam: s.definition(t.marker("take_lam")),
        func: s.definition(t.marker("func")),
    });

    // 3. Header open and compiled: hover, definition, and references work both
    // from the consumer and from the open header itself.
    expect(await s.errors("legacy.h")).toEqual([]);
    const openTrailing = s.definition(t.marker("trailing"));
    const openGreeting = s.definition(t.marker("greeting"));
    await t.show("open", {
        hover: s.hover(t.marker("sample")),
        sample: s.definition(t.marker("sample")),
        trailing: openTrailing,
        greeting: openGreeting,
        add: s.definition(t.marker("add")),
        branch: s.definition(t.marker("branch")),
        flag_a: s.definition(t.marker("flag_a")),
        flag_b: s.definition(t.marker("flag_b")),
        anon_field: s.definition(t.marker("anon_field")),
        take_lam: s.definition(t.marker("take_lam")),
        func: s.definition(t.marker("func")),
        references: s.references(t.marker("sample")),
        references_from_header: s.references(t.at("legacy.h", "#define |SAMPLE_MACRO")),
        flag_a_refs: s.references(t.marker("flag_a")),
    });
    expect(closedTrailing).toEqual(await openTrailing);
    expect(closedGreeting).toEqual(await openGreeting);

    // 4. Closing the header restores the disk index and inactive branches.
    s.close("legacy.h");
    await t.show("reclosed", {
        sample: s.definition(t.marker("sample")),
        branch: s.definition(t.marker("branch")),
        alt_branch: s.definition(t.marker("alt_branch")),
    });

    // 5. Converting the header to UTF-8 and saving invalidates the old
    // GB18030 identity mapping so navigation stays intact.
    s.open("legacy.h", { text: LEGACY_UTF8 });
    expect(await s.errors("legacy.h")).toEqual([]);
    s.save("legacy.h");
    await s.indexed();
    await t.show("saved as utf8", {
        sample: s.definition(t.marker("sample")),
        greeting: s.definition(t.marker("greeting")),
        flag_a: s.definition(t.marker("flag_a")),
        flag_b: s.definition(t.marker("flag_b")),
    });
});
