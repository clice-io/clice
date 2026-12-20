import { expect } from "vitest";
import { test } from "@clice/tools/testing";

// Two editor windows on one project: while the first holds the writer lock,
// the second serves in read-only mode without disturbing the first's control
// channel; once the first exits, the second promotes to writer automatically.
test("a second window serves read-only then promotes to writer", async (t) => {
    const first = await t.start();
    await first.indexed();
    t.disk.write("header.h", "#pragma once\n\nstruct Shared {\n    int y;\n};\n");
    await t.show("changed", first.errors("main.cpp"));

    const second = await t.start({
        env: { CLICE_TEST_WRITER_WAIT_MS: "200", CLICE_TEST_WRITER_POLL_MS: "100" },
    });
    // Asked while the second waits for the lock, answered once it enters read-only mode.
    const readOnlyErrors = second.errors("main.cpp");
    await t.show("guidance", await second.guidance());
    await t.show("read-only", readOnlyErrors);

    const promoted = await second.watch("writerPromoted");
    await first.stop();
    await promoted.reached();

    t.disk.write("header.h", "#pragma once\n\nstruct Shared {\n    int x;\n};\n");
    expect(await second.errors("main.cpp")).toEqual([]);
    await second.indexed();
    await t.cli("index");
});

// While the first window holds the writer lock, a read-only second window
// queries the persisted index, reloads its snapshot when the writer commits,
// and leaves the writer's control endpoint intact when shutting down.
test("read-only server refreshes snapshot when writer commits", async (t) => {
    const first = await t.start();
    await first.indexed();

    const second = await t.start({
        env: { CLICE_TEST_WRITER_WAIT_MS: "200", CLICE_TEST_WRITER_POLL_MS: "100" },
    });
    await second.guidance();
    await t.show("initial", second.workspaceSymbols("Shared"));

    t.disk.write(
        "header.h",
        "#pragma once\n\nstruct Shared {\n    int x;\n};\n\nstruct AddedByWriter {\n    int z;\n};\n",
    );
    await t.cli("index");
    // `first` may commit an intermediate save before its final pass finishes;
    // once `clice index` returns, `AddedByWriter` is durable on disk and
    // `second` either already picked it up or will on the next refresh tick.
    if ((await second.workspaceSymbols("AddedByWriter")).length === 0) {
        const refreshed = await second.watch("snapshotRefreshed");
        if ((await second.workspaceSymbols("AddedByWriter")).length === 0) {
            await refreshed.reached();
        }
    }
    await t.show("refreshed", second.workspaceSymbols("AddedByWriter"));

    // Stopping a read-only server must not unlink the active writer's endpoint.
    await second.stop();
    await t.cli("index");
});

// Starting a second server while the writer has not indexed yet (e.g. paused
// or cold indexing): open files still compile in read-only mode, and full
// background indexing starts automatically once the writer exits.
test("read-only server serves before any index is built", async (t) => {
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

// Shutting down while a document compile is parked on the initial handover
// wait must exit cleanly without reaching an unopened precompiled store.
test("shutdown during handover wait exits cleanly", async (t) => {
    const first = await t.start();
    await first.indexed();
    const second = await t.start({ env: { CLICE_TEST_WRITER_WAIT_MS: "60000" } });
    const pending = second.diagnostics("main.cpp").catch(() => null);
    await second.stop();
    await pending;
});
