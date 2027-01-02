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
// `#include` after existing leading `#include`s and never inside the macro,
// and ignores inactive `export module` declarations inside `#if 0`.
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
    s.edit("main.cpp", {
        replace: "#define TOP_MACRO(x) \\\n    extra::comp\n",
        with: '#if 0\nexport module fake;\n#endif\n#include "io.h"\n#define RUN_INACTIVE_MOD(x) extra::comp\n',
    });
    await t.show("inactive_module_include", s.completion(t.at("main.cpp", "extra::comp|")), {
        parts: ["insert", "edits"],
    });
    s.edit("main.cpp", {
        replace:
            '#if 0\nexport module fake;\n#endif\n#include "io.h"\n#define RUN_INACTIVE_MOD(x) extra::comp\n\nint main_anchor = io::flush();\n',
        with: "#define RUN_MOD(x) demo_val",
    });
    await t.show("eof_import_no_newline", s.completion(t.at("main.cpp", "demo_val|")), {
        parts: ["insert", "edits"],
    });
    s.edit("main.cpp", {
        replace: "#define RUN_MOD(x) demo_val",
        with: '#define RUN_BEFORE_EOF_INC(x) extra::comp(x)\n#include "io.h"',
    });
    await t.show("eof_include_no_newline", s.completion(t.at("main.cpp", "extra::comp|(x)")), {
        parts: ["insert", "edits"],
    });
});

// Multiline statement snippets inside `#define` carry `\` line continuations.
test("statement snippets splice newlines inside macro", async (t) => {
    const s = await t.start({
        config: { code_completion: { statement_snippets: true } },
        capabilities: {
            textDocument: { completion: { completionItem: { snippetSupport: true } } },
        },
    });
    await s.diagnostics("main.cpp");
    s.edit("main.cpp", {
        after: '#include "io.h"\n',
        insert: "#define LOOP(x) whi\n",
    });
    await t.show("while_snippet", s.completion(t.at("main.cpp", "#define LOOP(x) whi|")), {
        parts: ["insert"],
    });
});

// Macro body completion works in C translation units and stays silent inside a
// C struct body where no synthetic function wrapper is valid.
test("C macro body completion", async (t) => {
    const s = await t.start();
    await s.diagnostics("plain.c");
    await t.show("c_member", s.completion(t.marker("c_member")));
    await t.show("c_global", s.completion(t.marker("c_global")));
    await t.show("in_c_struct", s.completion(t.marker("in_c_struct")));
});
