import { expect } from "vitest";
import { test } from "@clice/tools/testing";

const PROGRESS = "clice/backgroundIndex";

test("pause cancels in-flight pass, preserves queue, and ends progress", async (t) => {
    const s = await t.start();
    await s.indexed();
    const created = s.client.progressTokens.filter((token) => token === PROGRESS).length;
    await s.client.progressed(PROGRESS, "end", created);
    const endsBefore = s.client.progressEvents.filter(
        (event) => event.token === PROGRESS && (event.value as { kind: string }).kind === "end",
    ).length;

    // Hold other.cpp inside its worker so pause lands mid-compile.
    const held = await s.park("compileUnit", "other.cpp", { at: "worker" });
    t.disk.edit("other.cpp", { replace: "return 2;", with: "return 20;" });
    expect(await s.poll("workspace")).toBe(1);
    await held.reached();

    const paused = await s.indexing("pause");
    expect(paused.paused).toBe(true);
    expect(paused.manual).toBe(true);
    expect(paused.leases).toBe(0);

    // Release the worker gate so the cooperative cancel finishes cleanly.
    await held.release();
    await s.sync();

    // Progress bar ended cleanly and the cancelled file stayed queued.
    await s.client.progressed(PROGRESS, "end", endsBefore + 1);
    const afterPause = await s.indexing("status");
    expect(afterPause.paused).toBe(true);
    expect(afterPause.running).toBe(false);
    expect(afterPause.queued).toBeGreaterThanOrEqual(1);
    expect(s.indexingStates().at(-1)).toEqual({ paused: true, manual: true, leases: 0 });

    // Resuming drains the queued file and notifies the client.
    const resumed = await s.indexing("resume");
    expect(resumed.paused).toBe(false);
    expect(resumed.manual).toBe(false);
    await s.indexed();
    const afterResume = await s.indexing("status");
    expect(afterResume.queued).toBe(0);
    expect(s.indexingStates().at(-1)).toEqual({ paused: false, manual: false, leases: 0 });
});

test("workers.indexing = manual starts paused and one-off reindex stays paused", async (t) => {
    const s = await t.start({ config: { workers: { indexing: "manual" } } });
    await s.sync();

    const initial = await s.indexing("status");
    expect(initial.paused).toBe(true);
    expect(initial.manual).toBe(true);
    expect(initial.leases).toBe(0);
    expect(initial.running).toBe(false);
    expect(initial.queued).toBe(2);
    expect(s.indexingStates().at(-1)).toEqual({ paused: true, manual: true, leases: 0 });

    // Disk edits while paused stay queued without starting a pass.
    t.disk.edit("main.cpp", { before: "int alpha()", insert: "int gamma() { return 3; }\n" });
    expect(await s.poll("workspace")).toBe(1);
    await s.sync();
    expect((await s.indexing("status")).queued).toBe(2);

    // One-off reindex drains the queue, persists symbols, and stays paused.
    await s.indexing("reindex");
    await s.sync();
    const afterReindex = await s.indexing("status");
    expect(afterReindex.paused).toBe(true);
    expect(afterReindex.manual).toBe(true);
    expect(afterReindex.running).toBe(false);
    expect(afterReindex.queued).toBe(0);
    expect(await s.workspaceSymbols("gamma")).toHaveLength(1);

    // Another edit stays queued until resumed via toggle.
    t.disk.edit("other.cpp", { before: "int beta()", insert: "int delta() { return 4; }\n" });
    expect(await s.poll("workspace")).toBe(1);
    await s.sync();
    expect((await s.indexing("status")).queued).toBe(1);

    const toggled = await s.indexing("toggle");
    expect(toggled.paused).toBe(false);
    expect(toggled.manual).toBe(false);
    await s.indexed();
    expect(await s.workspaceSymbols("delta")).toHaveLength(1);
});

test("readonly auto falls back to AST and readonly on does not deadlock when paused", async (t) => {
    const autoServer = await t.start({
        config: { workers: { indexing: "manual" } },
        lastRule: { readonly: "auto" },
    });
    await autoServer.sync();
    autoServer.open("main.cpp");
    const hover = await autoServer.hover(t.at("main.cpp", "int |alpha()"));
    expect(hover).not.toBeNull();
    const symbols = await autoServer.documentSymbols("main.cpp");
    expect(symbols.map((symbol) => symbol.name)).toEqual(["alpha"]);
    await autoServer.stop();

    const onServer = await t.start({
        config: { workers: { indexing: "manual" } },
        lastRule: { readonly: "on" },
    });
    await onServer.sync();
    onServer.open("other.cpp");
    // Must return promptly instead of hanging await_attempt while paused.
    const onSymbols = await onServer.documentSymbols("other.cpp");
    expect(onSymbols).toEqual([]);
});
