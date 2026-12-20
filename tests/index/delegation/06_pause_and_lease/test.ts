import { spawn, type ChildProcess } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";
import { expect } from "vitest";
import { cliceExecutable } from "../../../../tools/client/session.ts";
import { IndexingStateNotification, type IndexingStateParams } from "@clice/tools/protocol";
import { test, type Serve } from "@clice/tools/testing";

function waitForLine(child: ChildProcess): Promise<string> {
    return new Promise((resolve, reject) => {
        let buf = "";
        child.stdout?.setEncoding("utf8");
        child.stdout?.on("data", (chunk: string) => {
            buf += chunk;
            const nl = buf.indexOf("\n");
            if (nl >= 0) {
                resolve(buf.slice(0, nl).trim());
            }
        });
        child.once("exit", (code, signal) => {
            reject(
                new Error(
                    `child exited before printing line (code=${String(code)}, sig=${String(signal)})`,
                ),
            );
        });
    });
}

function waitForExit(child: ChildProcess): Promise<number | null> {
    if (child.exitCode !== null || child.signalCode !== null) {
        return Promise.resolve(child.exitCode);
    }
    return new Promise((resolve) => {
        child.once("exit", (code) => {
            resolve(code);
        });
    });
}

function nextIndexingState(
    s: Serve,
    match: (state: IndexingStateParams) => boolean,
): Promise<IndexingStateParams> {
    const latest = s.indexingStates().at(-1);
    if (latest !== undefined && match(latest)) {
        return Promise.resolve(latest);
    }
    return new Promise((resolve) => {
        const prev = s.indexingStates().length;
        const onState = (state: IndexingStateParams) => {
            if (match(state)) {
                resolve(state);
            }
        };
        s.client.onNotification(IndexingStateNotification, onState);
        for (const state of s.indexingStates().slice(prev)) {
            onState(state);
        }
    });
}

test(
    "clice index pause and resume control running server and one-off keeps pause",
    { errors: ["missing command after '--'"] },
    async (t) => {
        const s = await t.start();
        await s.indexed();

        // Empty command after `--` is rejected with exit code 2 without pausing.
        const bad = await t.cli(["index", "pause", "--"]);
        expect(bad.status).toBe(2);
        expect((await s.indexing("status")).paused).toBe(false);

        // Pause the running server via CLI; editor receives clice/indexingState.
        const paused = await t.cli(["index", "pause"]);
        expect(paused.status).toBe(0);
        expect((await s.indexing("status")).paused).toBe(true);
        expect((await s.indexing("status")).manual).toBe(true);
        expect(s.indexingStates().at(-1)).toEqual({ paused: true, manual: true, leases: 0 });

        // Disk edits while paused stay queued.
        t.disk.edit("main.cpp", {
            before: "int first_fn()",
            insert: "int paused_edit() { return 10; }\n",
        });
        expect(await s.poll("workspace")).toBe(1);
        await s.sync();
        expect((await s.indexing("status")).queued).toBe(1);

        // `clice index` against a paused server runs one-off and keeps pause.
        const reindexed = await t.cli(["index"]);
        expect(reindexed.status).toBe(0);
        const afterOneOff = await s.indexing("status");
        expect(afterOneOff.paused).toBe(true);
        expect(afterOneOff.manual).toBe(true);
        expect(afterOneOff.queued).toBe(0);
        expect(await s.workspaceSymbols("paused_edit")).toHaveLength(1);

        // Resume via CLI restores automatic indexing.
        const resumed = await t.cli(["index", "resume"]);
        expect(resumed.status).toBe(0);
        expect((await s.indexing("status")).paused).toBe(false);
        expect(s.indexingStates().at(-1)).toEqual({ paused: false, manual: false, leases: 0 });
    },
);

test(
    "clice index pause -- holds lease, nests, forwards exit code, and recovers on kill -9",
    { errors: ["background indexing is paused by an active lease"] },
    async (t) => {
        const s = await t.start();
        await s.indexed();

        // Normal exit and non-zero exit code forwarding.
        const ok = await t.cli(["index", "pause", "--", "node", "-e", "process.exit(0)"]);
        expect(ok.status).toBe(0);
        const fail = await t.cli(["index", "pause", "--", "node", "-e", "process.exit(42)"]);
        expect(fail.status).toBe(42);
        expect((await s.indexing("status")).leases).toBe(0);

        // Hold a long-lived lease, verify concurrent nesting, then SIGKILL holder.
        const holdScript =
            'process.stdout.write(String(process.pid) + "\\n"); process.stdin.resume();';
        const holder = spawn(
            cliceExecutable(),
            ["index", "pause", "--", process.execPath, "-e", holdScript],
            { cwd: t.root, stdio: ["pipe", "pipe", "ignore"] },
        );
        let innerPid: number | undefined;
        try {
            innerPid = Number(await waitForLine(holder));
            const st1 = await s.indexing("status");
            expect(st1.paused).toBe(true);
            expect(st1.manual).toBe(false);
            expect(st1.leases).toBe(1);

            // Concurrent `clice index` refuses while a lease is held.
            const blocked = await t.cli(["index"]);
            expect(blocked.status).toBe(2);

            // A second nested lease increments lease count and releases cleanly.
            const nestedScript =
                'process.stdout.write("ready\\n"); process.stdin.on("end", () => process.exit(0)); process.stdin.resume();';
            const nested = spawn(
                cliceExecutable(),
                ["index", "pause", "--", process.execPath, "-e", nestedScript],
                { cwd: t.root, stdio: ["pipe", "pipe", "ignore"] },
            );
            try {
                expect(await waitForLine(nested)).toBe("ready");
                expect((await s.indexing("status")).leases).toBe(2);
                const droppedToOne = nextIndexingState(s, (st) => st.leases === 1);
                nested.stdin.end();
                expect(await waitForExit(nested)).toBe(0);
                await droppedToOne;
            } finally {
                if (nested.exitCode === null && nested.signalCode === null) {
                    nested.kill("SIGKILL");
                    await waitForExit(nested);
                }
            }

            // Edit while lease 1 is still held: stays queued.
            t.disk.edit("other.cpp", {
                before: "int second_fn()",
                insert: "int after_kill() { return 99; }\n",
            });
            expect(await s.poll("workspace")).toBe(1);
            await s.sync();
            expect((await s.indexing("status")).queued).toBe(1);

            // Hard-kill lease holder: server observes EOF, releases lease, and resumes.
            const released = nextIndexingState(s, (st) => !st.paused && st.leases === 0);
            holder.kill("SIGKILL");
            await waitForExit(holder);
            await released;
            await s.indexed();
            expect(await s.workspaceSymbols("after_kill")).toHaveLength(1);
        } finally {
            if (holder.exitCode === null && holder.signalCode === null) {
                holder.kill("SIGKILL");
                await waitForExit(holder);
            }
            if (innerPid !== undefined) {
                try {
                    process.kill(innerPid, "SIGKILL");
                } catch {
                    // Already gone.
                }
            }
        }
    },
);

test("clice index pause -- runs command directly when no server is running", async (t) => {
    const ok = await t.cli([
        "index",
        "pause",
        "--",
        "node",
        "-e",
        'require("node:fs").writeFileSync("ran.txt", "ok")',
    ]);
    expect(ok.status).toBe(0);
    expect(fs.readFileSync(path.join(t.root, "ran.txt"), "utf8")).toBe("ok");

    const nonZero = await t.cli(["index", "pause", "--", "node", "-e", "process.exit(7)"]);
    expect(nonZero.status).toBe(7);
});
