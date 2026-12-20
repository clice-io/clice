import * as fs from "node:fs";
import * as path from "node:path";
import { expect } from "vitest";
import { test } from "@clice/tools/testing";

const GB18030_COMMENT = Buffer.from([0xd6, 0xd0, 0xce, 0xc4, 0xd7, 0xa2, 0xca, 0xcd]); // 中文注释
const GB18030_TRAILING = Buffer.from([
    0xd0, 0xd0, 0xce, 0xb2, 0xd6, 0xd0, 0xce, 0xc4, 0xd7, 0xa2, 0xca, 0xcd,
]); // 行尾中文注释
const GB18030_GREETING = Buffer.from([0xd6, 0xd0, 0xce, 0xc4]); // 中文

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
        '"\n#define ADD(a, b) ((a) + (b))\n\n#ifdef ALT_BRANCH\n#define BRANCH_MACRO 2\n#else\n#define BRANCH_MACRO 1\n#endif\n\nint legacy_func();\n',
    ),
]);

// A GB18030 header on disk whose editor buffer arrives over LSP as UTF-8:
// non-ASCII comments shift byte offsets between disk and open buffer, and
// non-ASCII string literals differ in raw bytes. Macro navigation must stay
// consistent whether the header is closed, opened before compiling, or open
// and compiled, while keeping distinct conditional definitions apart.
test(async (t) => {
    fs.writeFileSync(path.join(t.root, "legacy.h"), LEGACY_GB18030);

    const s = await t.start();
    await s.indexed();
    s.open("consumer.cpp");
    s.open("alt.cpp");

    // 1. Header closed: disk GB18030 index answers every macro and declaration.
    await t.show("closed", {
        sample: s.definition(t.marker("sample")),
        add: s.definition(t.marker("add")),
        branch: s.definition(t.marker("branch")),
        alt_branch: s.definition(t.marker("alt_branch")),
        func: s.definition(t.marker("func")),
        references: s.references(t.marker("sample")),
    });
    const closedTrailing = await s.definition(t.marker("trailing"));
    expect(closedTrailing).toHaveLength(1);
    expect(closedTrailing[0]?.path).toBe("legacy.h");
    expect(closedTrailing[0]?.range.start.line).toBe(3);
    const closedGreeting = await s.definition(t.marker("greeting"));
    expect(closedGreeting).toHaveLength(1);
    expect(closedGreeting[0]?.path).toBe("legacy.h");
    expect(closedGreeting[0]?.range.start.line).toBe(4);

    // 2. Header opened as UTF-8 buffer without a prior pull request on it:
    // definition compiles the outdated open buffer on demand instead of empty.
    s.open("legacy.h", { text: LEGACY_UTF8, pull: false });
    await t.show("open before compile", {
        sample: s.definition(t.marker("sample")),
        trailing: s.definition(t.marker("trailing")),
        greeting: s.definition(t.marker("greeting")),
        func: s.definition(t.marker("func")),
    });

    // 3. Header open and compiled: hover, definition, and references work both
    // from the consumer and from the open header itself.
    expect(await s.errors("legacy.h")).toEqual([]);
    await t.show("open", {
        hover: s.hover(t.marker("sample")),
        sample: s.definition(t.marker("sample")),
        trailing: s.definition(t.marker("trailing")),
        greeting: s.definition(t.marker("greeting")),
        add: s.definition(t.marker("add")),
        branch: s.definition(t.marker("branch")),
        func: s.definition(t.marker("func")),
        references: s.references(t.marker("sample")),
        references_from_header: s.references(t.at("legacy.h", "#define |SAMPLE_MACRO")),
    });

    // 4. Closing the header restores the disk index and inactive branches.
    s.close("legacy.h");
    await t.show("reclosed", {
        sample: s.definition(t.marker("sample")),
        branch: s.definition(t.marker("branch")),
        alt_branch: s.definition(t.marker("alt_branch")),
    });
});
