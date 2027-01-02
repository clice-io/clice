import { test } from "@clice/tools/testing";

// A `#define` typed at the end of the preamble reuses the PCH already built for
// the `#include`s above it, without waiting for any new PCH build.
test("preamble macro reuses PCH", async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    const park = await s.park("buildPch", "main.cpp", { at: "worker" });
    s.edit("main.cpp", {
        after: '#include "io.h"\n',
        insert: '#define DEBUG(x) io::println("%s %d", #x, x)\n',
    });
    await t.show(
        "qualified",
        s.completion(t.at("main.cpp", "#define DEBUG(x) io::|println"), ":"),
        { parts: ["insert", "edit"] },
    );
    await park.release();
});

// Auto-include inside a multi-line `#define` in the preamble inserts the
// `#include` after existing leading `#include`s and never inside the macro.
test("auto include places header outside macro body", async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        after: '#include "io.h"\n',
        insert: "#define RUN_EXTRA(x) \\\n    extra::comp\n",
    });
    await t.show("qualified_include", s.completion(t.at("main.cpp", "    extra::comp|")), {
        parts: ["insert", "edits"],
    });
    s.edit("main.cpp", {
        replace: '#include "io.h"\n#define RUN_EXTRA(x) \\\n    extra::comp\n',
        with: "#define TOP_MACRO(x) \\\n    extra::comp\n",
    });
    await t.show("top_without_includes", s.completion(t.at("main.cpp", "    extra::comp|")), {
        parts: ["insert", "edits"],
    });
});

// Macro body completion works in C translation units too.
test("C macro body completion", async (t) => {
    const s = await t.start();
    await s.diagnostics("plain.c");
    await t.show("c_member", s.completion(t.marker("c_member")));
    await t.show("c_global", s.completion(t.marker("c_global")));
});
