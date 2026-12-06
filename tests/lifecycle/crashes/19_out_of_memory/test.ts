import * as path from "node:path";
import { expect } from "vitest";
import { test, type TestContext } from "@clice/tools/testing";

const QUIET = {
    config: { diagnostics: { clang_tidy: false } },
    lastRule: { background_index: false },
};

function readMasterLog(t: TestContext): string {
    const logs = t.disk.list(".clice/logs/**/master.log");
    return logs.map((file) => t.disk.read(file)).join("\n");
}

function oomCount(master: string, workerPrefix = "SF"): number {
    const pattern = new RegExp(`Worker ${workerPrefix}-\\d+ ran out of memory at \\d+ MiB`);
    return master.split(/\r?\n/).filter((line) => pattern.test(line)).length;
}

test("compile allocation failure pauses with an out-of-memory note and no crash anomaly", async (t) => {
    const s = await t.start({
        ...QUIET,
        crash: { request: "compile", file: "main.cpp", kind: "oom" },
    });
    const add = t.marker("add");
    s.open("main.cpp");
    await t.show("hover", s.hover(add));
    await t.show("pushes", s.pushes("main.cpp"));
    expect(s.client.anomaliesInLogMessages()).toEqual([]);

    await s.sync();
    const masterBefore = readMasterLog(t);
    expect(masterBefore).not.toContain("[anomaly:WorkerCrash]");
    expect(oomCount(masterBefore)).toBe(1);

    // Asking again while unchanged does not trigger another OOM attempt.
    await t.show("hover asked again", s.hover(add));
    await s.sync();
    expect(oomCount(readMasterLog(t))).toBe(1);

    // A save retries once.
    s.save("main.cpp");
    await t.show("hover after a save", s.hover(add));
    await s.sync();
    expect(oomCount(readMasterLog(t))).toBe(2);
    expect(s.client.anomaliesInLogMessages()).toEqual([]);

    // The worker's log holds the OOM marker and stack trace.
    const workerLogs = t.disk
        .list(".clice/logs/**/*.log")
        .filter((file) => path.basename(file) !== "master.log")
        .map((file) => t.disk.read(file));
    expect(workerLogs.some((text) => text.includes("clice: out of memory"))).toBe(true);
    expect(workerLogs.some((text) => text.includes("=== CRASH STACK TRACE ==="))).toBe(true);
});

test("a pull shows the out-of-memory note with no bug-report link", async (t) => {
    const s = await t.start({
        ...QUIET,
        capabilities: { textDocument: { diagnostic: {} } },
        crash: { request: "compile", file: "main.cpp", kind: "oom" },
    });
    await t.show("pulled", s.diagnostics("main.cpp"), { parts: ["link"] });
    await t.show("pushes", s.pushes("main.cpp"));
    expect(s.client.anomaliesInLogMessages()).toEqual([]);
});

test("concurrent background allocation failure stops after one retry", async (t) => {
    const PROGRESS = "clice/backgroundIndex";
    t.disk.write({ "other.cpp": "int other() { return 1; }\n" });
    t.disk.database({ "other.cpp": [] });
    const s = await t.start({
        config: { diagnostics: { clang_tidy: false }, workers: { background: 1, max: 1 } },
        crash: { request: "compileUnit", file: "main.cpp", kind: "oom" },
    });
    await s.indexed();
    const created = s.client.progressTokens.filter((token) => token === PROGRESS).length;
    await s.client.progressed(PROGRESS, "end", created);

    // Hold other.cpp in the stateful worker so main.cpp's background index
    // never runs alone.
    const park = await s.park("compile", "other.cpp", { at: "worker" });
    s.open("other.cpp", { pull: false });
    const compiled = s.diagnostics("other.cpp");
    await park.reached();

    const ends = s.client.progressEvents.filter(
        (event) => event.token === PROGRESS && (event.value as { kind?: string }).kind === "end",
    ).length;
    t.disk.database();
    expect(await s.poll("cdb")).toBe(1);
    await s.client.progressed(PROGRESS, "end", ends + 1);

    await park.release();
    await compiled;
    await s.sync();
    expect(oomCount(readMasterLog(t), "SL")).toBe(2);
    expect(s.client.anomaliesInLogMessages()).toEqual([]);
});
