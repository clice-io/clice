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

function oomCount(master: string): number {
    return master
        .split(/\r?\n/)
        .filter((line) => /Worker SF-\d+ ran out of memory at \d+ MiB/.test(line)).length;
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
