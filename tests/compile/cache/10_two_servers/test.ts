import { expect } from "vitest";
import { test } from "@clice/tools/testing";

// Two editor windows on one project: while the first holds the writer lock,
// the second serves open files in foreground-only mode without disturbing the
// first's control channel; once the first exits, the second promotes to writer
// automatically.
test("a second window serves open files then promotes to writer", async (t) => {
    const first = await t.start();
    await first.indexed();
    t.disk.write("header.h", "#pragma once\n\nstruct Shared {\n    int y;\n};\n");
    await t.show("changed", first.errors("main.cpp"));

    const second = await t.start({
        env: { CLICE_TEST_WRITER_WAIT_MS: "200", CLICE_TEST_WRITER_POLL_MS: "100" },
    });
    // Asked while the second waits for the lock, answered once foreground mode opens.
    const foregroundErrors = second.errors("main.cpp");
    await t.show("guidance", await second.guidance());
    await t.show("foreground", foregroundErrors);

    const promoted = await second.watch("writerPromoted");
    await first.stop();
    await promoted.reached();

    t.disk.write("header.h", "#pragma once\n\nstruct Shared {\n    int x;\n};\n");
    expect(await second.errors("main.cpp")).toEqual([]);
    await second.indexed();
    await t.cli("index");
});

// Stopping a contended second window must leave the active writer's control
// endpoint intact so `clice index` still delegates to the writer.
test("stopping a contended server leaves the writer control endpoint intact", async (t) => {
    const first = await t.start();
    await first.indexed();

    const second = await t.start({
        env: { CLICE_TEST_WRITER_WAIT_MS: "200", CLICE_TEST_WRITER_POLL_MS: "100" },
    });
    expect((await second.guidance()).length).toBe(1);
    expect(await second.errors("main.cpp")).toEqual([]);

    await second.stop();
    await t.cli("index");
});

// Starting a second server while the writer has not indexed yet (e.g. paused
// or cold indexing): open files still compile locally, and full background
// indexing starts automatically once the writer exits.
test("contended server serves before any index is built and promotes", async (t) => {
    const first = await t.start({ config: { workers: { indexing: "manual" } } });
    await first.sync();
    const second = await t.start({
        env: { CLICE_TEST_WRITER_WAIT_MS: "200", CLICE_TEST_WRITER_POLL_MS: "100" },
    });
    expect((await second.guidance()).length).toBe(1);
    expect(await second.errors("main.cpp")).toEqual([]);

    const promoted = await second.watch("writerPromoted");
    await first.stop();
    await promoted.reached();
    await second.indexed();
    await t.show("promoted symbols", second.workspaceSymbols("Shared"));
});

// Shutting down while document compiles and stateless requests are parked on
// the initial handover wait must exit cleanly without reaching an unopened
// precompiled store.
test("shutdown during handover wait exits cleanly", async (t) => {
    const first = await t.start();
    await first.indexed();
    const second = await t.start({ env: { CLICE_TEST_WRITER_WAIT_MS: "60000" } });
    const pendingDiag = second.diagnostics("main.cpp").catch(() => null);
    const pendingComp = second.completion(t.at("main.cpp", "return s.|x;")).catch(() => null);
    await second.stop();
    await Promise.all([pendingDiag, pendingComp]);
});

// When the writer changes a persisted header context choice before exiting,
// promoting the contended server reloads that choice and invalidates the
// header's already-compiled AST so it recompiles under the new host.
test("promotion recompiles open header when writer changed its context choice", async (t) => {
    t.disk.write(
        "header.h",
        "#pragma once\n\nstruct Shared {\n    int x;\n};\n\n#ifdef ALT_HOST\nint only_in_alt() { return missing_alt_symbol; }\n#endif\n",
    );
    t.disk.write(
        "alt.cpp",
        '#define ALT_HOST 1\n#include "header.h"\nint alt_use() { return 0; }\n',
    );

    const first = await t.start();
    await first.indexed();
    first.open("header.h");
    expect((await first.switchContext("header.h", "main.cpp")).success).toBe(true);
    await t.cli("index");

    const second = await t.start({
        env: { CLICE_TEST_WRITER_WAIT_MS: "200", CLICE_TEST_WRITER_POLL_MS: "100" },
    });
    expect((await second.guidance()).length).toBe(1);
    expect(await second.errors("header.h")).toEqual([]);

    const promoted = await second.watch("writerPromoted");
    expect((await first.switchContext("header.h", "alt.cpp")).success).toBe(true);
    await first.stop();
    await promoted.reached();

    await t.show("switched after promotion", second.errors("header.h"));
});

// When the contended server switches header A locally while the writer
// switches header B before exiting, promotion merges choices per-file so both
// choices stand after promotion.
test("promotion merges independent context edits per file", async (t) => {
    t.disk.write(
        "header.h",
        "#pragma once\n\nstruct Shared {\n    int x;\n};\n\n#ifdef ALT_A\nint err_a() { return missing_a; }\n#endif\n",
    );
    t.disk.write(
        "other.h",
        "#pragma once\n\n#ifdef ALT_B\nint err_b() { return missing_b; }\n#endif\n",
    );
    t.disk.write(
        "main.cpp",
        '#include "header.h"\n#include "other.h"\nint main() { Shared s{0}; return s.x; }\n',
    );
    t.disk.write(
        "alt.cpp",
        '#define ALT_A 1\n#define ALT_B 1\n#include "header.h"\n#include "other.h"\nint alt_use() { return 0; }\n',
    );

    const first = await t.start();
    await first.indexed();
    first.open("other.h");
    expect((await first.switchContext("other.h", "main.cpp")).success).toBe(true);
    await t.cli("index");

    const second = await t.start({
        env: { CLICE_TEST_WRITER_WAIT_MS: "200", CLICE_TEST_WRITER_POLL_MS: "100" },
    });
    expect((await second.guidance()).length).toBe(1);
    second.open("header.h");
    second.open("other.h");
    expect((await second.switchContext("header.h", "alt.cpp")).success).toBe(true);
    expect(await second.errors("other.h")).toEqual([]);

    const promoted = await second.watch("writerPromoted");
    expect((await first.switchContext("other.h", "alt.cpp")).success).toBe(true);
    await first.stop();
    await promoted.reached();

    await t.show("local header.h kept", second.errors("header.h"));
    await t.show("writer other.h adopted", second.errors("other.h"));
});
