import { expect } from "vitest";
import { test } from "@clice/tools/testing";

test("cdb new entry indexed", async (t) => {
    t.disk.database({ "main.cpp": [] });
    const s = await t.start();
    await s.sync();
    expect(await s.errors("main.cpp")).toEqual([]);
    t.disk.database({ "main.cpp": [], "lib.cpp": [] });
    expect(await s.poll("cdb")).toBe(1);
    await s.indexed();
    await t.show("added", s.workspaceSymbols("feature_"));
});

test("cdb flag change reindexes closed", async (t) => {
    const s = await t.start();
    await s.sync();
    expect(await s.errors("main.cpp")).toEqual([]);
    await s.indexed();
    await t.show("before", s.workspaceSymbols("feature_"));
    // Only lib.cpp's flags change, not its bytes: the database's change
    // alone must queue it again, and its index built under the old flags
    // answers until the reindex merges.
    const reindex = await s.park("index", "lib.cpp", { at: "reply" });
    t.disk.database({ "main.cpp": ["-DFEATURE"], "lib.cpp": ["-DFEATURE"] });
    expect(await s.poll("cdb")).toBe(1);
    await reindex.reached();
    await t.show("during", s.workspaceSymbols("feature_"));
    await reindex.release();
    await s.indexed();
    await t.show("after", s.workspaceSymbols("feature_"));
});

test("only the command still changed at dispatch reindexes", async (t) => {
    const s = await t.start();
    await s.indexed();
    await s.indexing("pause");
    t.disk.database({ "main.cpp": ["-DFEATURE"], "lib.cpp": ["-DFEATURE"] });
    expect(await s.poll("cdb")).toBe(1);
    t.disk.database({ "main.cpp": [], "lib.cpp": ["-DFEATURE"] });
    expect(await s.poll("cdb")).toBe(1);
    await s.indexing("resume");
    await s.indexed();

    const { files } = await s.counts();
    expect(files["main.cpp"]?.index).toBe(1);
    expect(files["lib.cpp"]?.index).toBe(2);
    await t.show("after", s.workspaceSymbols("feature_"));
});

test("restoring a command retries a failed index", async (t) => {
    const s = await t.start();
    await s.indexed();
    t.disk.database({ "main.cpp": ["--target=nonsense-arch-xyz"], "lib.cpp": [] });
    expect(await s.poll("cdb")).toBe(1);
    expect((await s.sync()).failed).toEqual(["main.cpp"]);

    t.disk.database();
    expect(await s.poll("cdb")).toBe(1);
    await s.indexed();
});

test("restoring a command supersedes a running compile", async (t) => {
    const s = await t.start();
    await s.indexed();
    const held = await s.park("index", "lib.cpp", { at: "reply" });
    t.disk.database({ "main.cpp": [], "lib.cpp": ["-DFEATURE"] });
    expect(await s.poll("cdb")).toBe(1);
    await held.reached();
    t.disk.database();
    expect(await s.poll("cdb")).toBe(1);
    s.open("lib.cpp");
    await held.release();
    await s.indexed();
    expect((await s.counts()).files["lib.cpp"]?.index).toBe(3);
    await t.show("restored", s.workspaceSymbols("feature_"));
});

// The flags change while no server runs: the next one's load owes lib.cpp
// a reindex, and its index built under the old flags answers meanwhile —
// here, the background index waiting out a long idle delay, until the end.
test("cdb flag change while down keeps the index", async (t) => {
    const s = await t.start();
    await s.indexed();
    await s.stop();
    t.disk.database({ "main.cpp": ["-DFEATURE"], "lib.cpp": ["-DFEATURE"] });
    const down = await t.start({ config: { workers: { background_delay_ms: 600_000 } } });
    await t.show("after restart", down.workspaceSymbols("feature_"));
});
