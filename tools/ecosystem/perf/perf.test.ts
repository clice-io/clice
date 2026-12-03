/// Tests for the perf tables: medians per server, ratios of the medians,
/// a scenario over many files pooled by its files' ratios, a variant
/// compared with the same variant of the other server, and what clice
/// spends more of than a baseline.

import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { expect, test } from "vitest";
import { perfResults } from "../fixtures.ts";
import { perfReport } from "../report.ts";
import { slower, tables } from "./compare.ts";
import { TimeoutError } from "../../promise.ts";
import { failureOf, type PerfOptions } from "./perf.ts";
import { runOrder } from "./scenarios.ts";
import { RunFailure, Session, type PerfContext } from "./session.ts";
import type { PerfResults, RunResult } from "./results.ts";

function run(
    server: RunResult["server"],
    scenario: string,
    series: Record<string, number[]>,
    extra: Partial<RunResult> = {},
): RunResult {
    return {
        server,
        scenario,
        label: "a.cpp",
        run: 1,
        series,
        sizes: {},
        values: {},
        snapshots: {},
        ...extra,
    };
}

function results(runs: RunResult[]): PerfResults {
    return perfResults({ runs });
}

test("a measure's medians and p90s per server, and the ratio of the medians", () => {
    const lines = tables([
        results([
            run("clice", "editLoop", { edit: [10, 20, 30] }),
            run("clangd", "editLoop", { edit: [40, 40, 40] }),
            run("clice", "editLoop", { edit: [] }, { error: "clice exited with SIGSEGV" }),
        ]),
    ]);
    expect(lines).toContain(
        "| scenario | measure | clice p50 | clice p90 | clangd p50 | clangd p90 | clice/clangd |",
    );
    expect(lines).toContain("| editLoop a.cpp | failed runs | 1 | – | 0 | – | – |");
    expect(lines).toContain("| editLoop a.cpp | edit | 20.0 | 20.0 | 40.0 | 40.0 | 0.50× |");
});

test("a scenario over many files takes the median of its files' ratios", () => {
    const sample = (server: RunResult["server"], file: string, open: number, variant?: string) =>
        run(
            server,
            "sample",
            { open: [open] },
            {
                label: "3 files",
                file,
                ...(variant === undefined ? {} : { variant }),
            },
        );
    const lines = tables([
        results([
            sample("clangd", "a", 100),
            sample("clangd", "b", 10),
            sample("clangd", "c", 1000),
            sample("clice", "a", 200),
            sample("clice", "b", 10),
            sample("clice", "c", 3000),
            sample("clice", "a", 400, "no PCH"),
            sample("clice", "b", 40, "no PCH"),
            sample("clice", "c", 4000, "no PCH"),
        ]),
    ]);
    expect(lines).toContain(
        "| sample 3 files | open | 100 | 100 | 200 | 200 | 400 | 400 | 2.00× | 4.00× |",
    );
});

test("a variant compares with the other server's same variant", () => {
    const start = (server: RunResult["server"], ms: number, variant?: string) =>
        run(server, "sample", { open: [ms] }, variant === undefined ? {} : { variant });
    const lines = tables([
        results([
            start("clangd", 50, "no cache"),
            start("clangd", 10),
            start("clice", 100, "no cache"),
            start("clice", 30),
        ]),
    ]);
    expect(lines).toContain(
        "| sample a.cpp | open | 50.0 | 50.0 | 10.0 | 10.0 | 100 | 100 | 30.0 | 30.0 | 2.00× | 3.00× |",
    );
});

test("a failed run's samples stay out of the medians", () => {
    const lines = tables([
        results([
            run("clice", "editLoop", { edit: [100] }),
            run("clice", "editLoop", { edit: [1] }, { error: "timed out after 600000ms" }),
            run("clangd", "editLoop", { edit: [100] }),
        ]),
    ]);
    expect(lines).toContain("| editLoop a.cpp | edit | 100 | 100 | 100 | 100 | 1.00× |");
});

test("every measure a run took is a row, a baseline a ratio of its own", () => {
    const measured = (server: RunResult["server"], scale: number) =>
        run(
            server,
            "index",
            { index: [10 * scale] },
            {
                sizes: { references: 4 },
                values: { "index MB on disk": 2 * scale },
                memory: {
                    peak: { root: 1, child: 2, total: 3 * scale },
                    end: { root: scale, children: scale },
                    roles: {},
                    cpu: 5,
                },
                snapshots: { indexed: { t: 1, total: 7 * scale, roles: {}, cpu: 1 } },
            },
        );
    const lines = tables([
        results([measured("clice", 1), measured("clangd", 2), measured("baseline", 4)]),
    ]);
    const row = (measure: string) =>
        lines.find((line) => line.startsWith(`| index a.cpp | ${measure} |`));
    expect(lines[4]).toBe(
        "| scenario | measure | clice p50 | clice p90 | clangd p50 | clangd p90 | baseline p50 | baseline p90 | clice/clangd | clice/baseline |",
    );
    expect(row("index")).toBe(
        "| index a.cpp | index | 10.0 | 10.0 | 20.0 | 20.0 | 40.0 | 40.0 | 0.50× | 0.25× |",
    );
    expect(row("references size")).toBe(
        "| index a.cpp | references size | 4.0 | 4.0 | 4.0 | 4.0 | 4.0 | 4.0 | 1.00× | 1.00× |",
    );
    expect(row("index MB on disk")?.split(" | ")[2]).toBe("2.0");
    expect(row("peak memory MB")?.split(" | ")[4]).toBe("6.0");
    expect(row("end memory MB")?.split(" | ")[6]).toBe("8.0");
    expect(row("CPU s")?.split(" | ")[2]).toBe("5.0");
    expect(row("memory indexed MB")?.split(" | ")[2]).toBe("7.0");
});

test("another machine's runs get a table of their own", () => {
    const other = results([run("clice", "editLoop", { edit: [5] })]);
    other.env = { ...other.env, cpuModel: "another cpu" };
    const lines = tables([results([run("clice", "editLoop", { edit: [7] })]), other]);
    expect(lines.filter((line) => line === "### p/editing")).toHaveLength(2);
    expect(lines.filter((line) => line.startsWith("| editLoop a.cpp | edit |"))).toEqual([
        "| editLoop a.cpp | edit | 7.0 | 7.0 |",
        "| editLoop a.cpp | edit | 5.0 | 5.0 |",
    ]);
});

test("a perf job's summary: its new failures, the known ones, then the tables", () => {
    const text = perfReport({
        ...results([run("clice", "editLoop", { edit: [7] })]),
        failures: [
            {
                kind: "crash",
                file: "a.cpp",
                request: "editLoop",
                detail: "clice, run 1: clice exited with SIGSEGV",
                repro: "run it",
            },
        ],
        known: [
            {
                kind: "hang",
                file: "a.cpp, 1000 MB",
                request: "limitedIndex",
                detail: "clice, run 1: not idle",
                repro: "r",
                issue: "11-01#1",
            },
        ],
    });
    expect(text).toContain("# perf p/editing on linux: 1 new failures, 1 known");
    expect(text).toContain("## Runs clice crashed in (1)\n\n### a.cpp, editLoop");
    expect(text).toContain("## Known failures (1)\n\n### 11-01#1: a.cpp, 1000 MB, limitedIndex");
    expect(text).toContain("| editLoop a.cpp | edit | 7.0 | 7.0 |");
});

test("a run fails as the worst of its reasons: a crash before the hang it caused", () => {
    const options = {
        job: { kind: "perf", name: "p/editing" },
        clice: "/c",
        dir: "/d",
    } as unknown as PerfOptions;
    const failed = (...errors: unknown[]) => {
        const result = run("clice", "editLoop", {});
        const session = new Session({} as PerfContext, result);
        for (const error of errors) {
            session.fail(error);
        }
        return failureOf(result, options);
    };
    const hang = new TimeoutError("timed out after 600000ms: hover");
    const crash = new RunFailure("crash", "clice exited with SIGSEGV");
    expect(failed(hang, crash).kind).toBe("crash");
    expect(failed(hang, crash).detail).toBe(
        "clice, run 1: timed out after 600000ms: hover; clice exited with SIGSEGV",
    );
    expect(failed(new RunFailure("hang", "clice exited with SIGKILL")).kind).toBe("hang");
    expect(failed(new RunFailure("anomaly", "clice logged: …"), hang).kind).toBe("hang");
    expect(failed(new Error("Request textDocument/hover failed with message: no")).kind).toBe(
        "server",
    );
    expect(failed(new Error("x")).repro).toBe(
        "CLICE_EXECUTABLE=/c pixi run node tools/ecosystem/run.ts perf p/editing --dir /d --scenario editLoop",
    );
});

test("a measure sampled once a side is slower only past 1.5× the baseline", () => {
    const index = (server: RunResult["server"], ms: number, hover: number, variant?: string) =>
        run(
            server,
            "index",
            { index: [ms], hover: [hover] },
            {
                sizes: { hover: server === "clice" ? 900 : 100 },
                values: {
                    "indexed files": server === "clice" ? 30 : 20,
                    "index MB on disk": server === "clice" && variant === undefined ? 80 : 50,
                },
                ...(variant === undefined ? {} : { variant }),
            },
        );
    const found = slower(
        results([
            index("clice", 140, 5),
            index("baseline", 100, 4),
            index("clice", 320, 50, "no PCH"),
            index("baseline", 300, 50, "no PCH"),
        ]),
    );
    expect(found).toEqual([
        {
            scenario: "index",
            name: "index a.cpp",
            measure: "index MB on disk",
            clice: "80.0",
            baseline: "50.0",
            clicePerBaseline: 1.6,
            samples: 1,
            order: "clice first",
        },
    ]);
    const more = slower(
        results([index("clice", 160, 60, "no PCH"), index("baseline", 100, 40, "no PCH")]),
    );
    expect(more.map(({ measure }) => measure)).toEqual(["index (no PCH)", "hover (no PCH)"]);
    expect(slower(results([index("clice", 500, 50), index("clangd", 100, 40)]))).toEqual([]);
});

test("with three pairs or more, slower past 1.2× in so many pairs that chance is unlikely", () => {
    const opens = (clice: number[], baseline: number[]) =>
        slower(
            results(
                clice.flatMap((ms, index) => [
                    run("clice", "coldStart", { open: [ms] }, { run: index + 1 }),
                    run(
                        "baseline",
                        "coldStart",
                        { open: [baseline[index] ?? 0] },
                        { run: index + 1 },
                    ),
                ]),
            ),
        ).map(({ measure, samples }) => [measure, samples]);
    const base = [10, 10, 10, 10, 10];
    expect(opens([12, 13, 11, 14, 12], base)).toEqual([["open", 5]]);
    // Five pairs need all five: four of five a coin shows too often.
    expect(opens([12, 13, 9, 14, 12], base)).toEqual([]);
    expect(opens([11, 11, 11, 11, 11], base)).toEqual([]);
    // Ten pairs need eight.
    const ten = [10, 10, 10, 10, 10, 10, 10, 10, 10, 10];
    expect(opens([13, 13, 13, 13, 13, 13, 13, 13, 9, 9], ten)).toEqual([["open", 10]]);
    expect(opens([13, 13, 13, 13, 13, 13, 13, 9, 9, 9], ten)).toEqual([]);
});

test("a run's series is one pair, its samples taken at their median", () => {
    const repeats = (clice: number, baseline: number) =>
        slower(
            results([
                run("clice", "warmRequests", { hover: Array<number>(30).fill(clice) }),
                run("baseline", "warmRequests", { hover: Array<number>(30).fill(baseline) }),
            ]),
        ).map(({ measure, samples }) => [measure, samples]);
    // One session of a binary can be slower than another of the same binary
    // in every request it asks, as on macOS runners.
    expect(repeats(13.7, 10)).toEqual([]);
    expect(repeats(16, 10)).toEqual([["hover", 1]]);
});

test("runs that failed on either side pair with nothing", () => {
    const start = (server: RunResult["server"], pair: number, error?: string) =>
        run(
            server,
            "coldStart",
            { initialize: [server === "clice" ? 200 : 100] },
            { run: pair, ...(error === undefined ? {} : { error }) },
        );
    expect(
        slower(
            results([
                start("clice", 1),
                start("baseline", 1, "crashed"),
                start("clice", 2, "crashed"),
                start("baseline", 2),
            ]),
        ),
    ).toEqual([]);
});

test("the pairs say which server ran first, and the order swaps run by run", () => {
    const start = (server: RunResult["server"], ms: number, pair: number) =>
        run(server, "coldStart", { initialize: [ms] }, { run: pair });
    const order = (runs: RunResult[]) => slower(results(runs)).map((each) => each.order);
    const pairs = [1, 2, 3].flatMap((pair) =>
        runOrder(["clice", "baseline"], pair, 0).map((server) =>
            start(server, server === "clice" ? 30 : 20, pair),
        ),
    );
    expect(pairs.map(({ server }) => server)).toEqual([
        "baseline",
        "clice",
        "clice",
        "baseline",
        "baseline",
        "clice",
    ]);
    expect(order(pairs)).toEqual(["both"]);
    expect(
        order([1, 2, 3].flatMap((pair) => [start("clice", 30, pair), start("baseline", 20, pair)])),
    ).toEqual(["clice first"]);
    expect(runOrder(["clice", "baseline"], 1, 1)).toEqual(["clice", "baseline"]);
});

test("a failed run's sessions are kept where clice's rotation leaves them", () => {
    const workspace = fs.mkdtempSync(path.join(os.tmpdir(), "clice-perf-logs-"));
    try {
        const logs = path.join(workspace, ".clice", "logs");
        for (const session of ["2026-12-03_10-00-00_1", "2026-12-03_10-05-00_2"]) {
            fs.mkdirSync(path.join(logs, session), { recursive: true });
            fs.writeFileSync(path.join(logs, session, "master.log"), session);
        }
        const keep = (session: string, error?: string) => {
            new Session(
                { workspace } as PerfContext,
                run(
                    "clice",
                    "index",
                    {},
                    { logs: [session], ...(error === undefined ? {} : { error }) },
                ),
            ).keepFailedLogs();
        };
        keep("2026-12-03_10-00-00_1", "clice exited with code 1");
        keep("2026-12-03_10-05-00_2");
        expect(fs.readdirSync(path.join(logs, "failed"))).toEqual(["2026-12-03_10-00-00_1"]);
        expect(
            fs.readFileSync(
                path.join(logs, "failed", "2026-12-03_10-00-00_1", "master.log"),
                "utf8",
            ),
        ).toBe("2026-12-03_10-00-00_1");
    } finally {
        fs.rmSync(workspace, { recursive: true, force: true });
    }
});

test("a perf job's summary lists what clice spends more of, with the command per scenario", () => {
    const text = perfReport({
        ...results([
            run("clice", "index", { index: [120] }),
            run("baseline", "index", { index: [100] }),
        ]),
        slower: [
            {
                scenario: "index",
                name: "index a.cpp",
                measure: "index",
                clice: "120",
                baseline: "100",
                clicePerBaseline: 1.2,
                samples: 1,
                order: "clice first",
                repro: "run index",
            },
        ],
    });
    expect(text).toContain("# perf p/editing on linux: green, 1 slower");
    expect(text).toContain(
        "## Slower or heavier than the baseline (1)\n\n| scenario | measure | clice p50 | baseline p50 | clice/baseline | pairs | first |\n|---|---|---:|---:|---:|---:|---|\n| index a.cpp | index | 120 | 100 | 1.20× | 1 | clice first |\n\nReproduce:\n\n- index: `run index`",
    );
});

test("a run against the baseline alone is run again so", () => {
    const options = {
        job: { kind: "perf", name: "p/editing" },
        clice: "/c",
        dir: "/d",
        baseline: "/b/clice",
        clangd: false,
        dropCaches: true,
    } as unknown as PerfOptions;
    expect(failureOf(run("clice", "index", {}, { error: "x" }), options).repro).toBe(
        "CLICE_EXECUTABLE=/c pixi run node tools/ecosystem/run.ts perf p/editing --dir /d --scenario index --baseline /b/clice --no-clangd --drop-caches",
    );
});
