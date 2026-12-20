import { spawn, type ChildProcess } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";
import { expect } from "vitest";
import { serverEnv } from "@clice/tools/process_gate";
import { cliceExecutable } from "@clice/tools/session";
import { test } from "@clice/tools/testing";

function waitForLine(child: ChildProcess): Promise<string> {
    return new Promise((resolve, reject) => {
        let buf = "";
        let err = "";
        child.stdout?.setEncoding("utf8");
        child.stderr?.setEncoding("utf8");
        child.stderr?.on("data", (chunk: string) => {
            err += chunk;
        });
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
                    `child exited before printing line (code=${String(code)}, sig=${String(signal)}, stderr=${JSON.stringify(err.trim())})`,
                ),
            );
        });
    });
}

function killPid(pid: number | undefined): void {
    if (pid === undefined || !Number.isInteger(pid) || pid <= 0) {
        return;
    }
    try {
        process.kill(pid, "SIGKILL");
    } catch {
        // Already gone.
    }
}

function closePipes(child: ChildProcess | undefined): void {
    if (child === undefined) {
        return;
    }
    child.stdin?.on("error", () => undefined);
    child.stdin?.end();
    child.stdout?.destroy();
    child.stderr?.destroy();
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

function diag(msg: string): void {
    process.stderr.write(`[diag-06] ${msg}\n`);
}

test(
    "clice index pause and resume control running server and one-off keeps pause",
    { errors: ["missing command after '--'"] },
    async (t) => {
        diag(`test1 start worker=${String(process.pid)}`);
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
        await t.show("paused edit", s.workspaceSymbols("paused_edit"));

        // Resume via CLI restores automatic indexing.
        const resumed = await t.cli(["index", "resume"]);
        expect(resumed.status).toBe(0);
        expect((await s.indexing("status")).paused).toBe(false);
        expect(s.indexingStates().at(-1)).toEqual({ paused: false, manual: false, leases: 0 });
        diag("test1 done");
    },
);

test(
    "clice index pause -- holds lease, nests, forwards exit code, and recovers on kill -9",
    { errors: ["background indexing is paused by an active lease"] },
    async (t) => {
        diag(`test2 start worker=${String(process.pid)}`);
        const s = await t.start();
        diag(`test2 started server=${String(s.client.child.pid)}`);
        await s.indexed();
        diag("test2 indexed");

        // Normal exit and non-zero exit code forwarding.
        const beforeOk = s.indexingStates().length;
        const ok = await t.cli(["index", "pause", "--", "node", "-e", "process.exit(0)"]);
        diag(`test2 ok status=${String(ok.status)} states=${String(s.indexingStates().length)}`);
        expect(ok.status).toBe(0);
        expect(ok.stderr.trim()).toBe("");
        await s.waitIndexingState((st) => !st.paused && st.leases === 0, beforeOk);
        diag("test2 after ok waitIndexingState");

        const beforeFail = s.indexingStates().length;
        const fail = await t.cli(["index", "pause", "--", "node", "-e", "process.exit(42)"]);
        diag(
            `test2 fail status=${String(fail.status)} states=${String(s.indexingStates().length)}`,
        );
        expect(fail.status).toBe(42);
        expect(fail.stderr.trim()).toBe("");
        await s.waitIndexingState((st) => !st.paused && st.leases === 0, beforeFail);
        expect((await s.indexing("status")).leases).toBe(0);
        diag("test2 after fail");

        const cliEnv = serverEnv();

        // Hold a long-lived lease, verify concurrent nesting, then SIGKILL holder.
        const holdScript =
            'process.stdin.on("end", () => process.exit(0)); process.stdin.resume(); process.stdout.write(String(process.pid) + "\\n");';
        const holder = spawn(
            cliceExecutable(),
            ["index", "pause", "--", process.execPath, "-e", holdScript],
            { cwd: t.root, env: cliEnv, stdio: ["pipe", "pipe", "pipe"] },
        );
        diag(`test2 spawned holder=${String(holder.pid)}`);
        let innerPid: number | undefined;
        let nested: ChildProcess | undefined;
        let nestedPid: number | undefined;
        try {
            innerPid = Number(await waitForLine(holder));
            diag(`test2 holder innerPid=${String(innerPid)}`);
            expect(Number.isInteger(innerPid) && innerPid > 0).toBe(true);
            const st1 = await s.indexing("status");
            expect(st1.paused).toBe(true);
            expect(st1.manual).toBe(false);
            expect(st1.leases).toBe(1);

            // Concurrent `clice index` refuses while a lease is held.
            const blocked = await t.cli(["index"]);
            expect(blocked.status).toBe(2);
            diag("test2 after blocked");

            // A second nested lease increments lease count and releases cleanly.
            nested = spawn(
                cliceExecutable(),
                ["index", "pause", "--", process.execPath, "-e", holdScript],
                { cwd: t.root, env: cliEnv, stdio: ["pipe", "pipe", "pipe"] },
            );
            diag(`test2 spawned nested=${String(nested.pid)}`);
            let watchdog: ChildProcess | undefined;
            if (process.platform === "darwin") {
                const pids = [
                    s.client.child.pid,
                    holder.pid,
                    innerPid,
                    nested.pid,
                    process.pid,
                    process.ppid,
                ]
                    .filter((p): p is number => typeof p === "number" && p > 0)
                    .join(" ");
                const script = [
                    "sleep 15",
                    'echo "[diag-06-wd] === STALL 15s ==="',
                    'ps -axo pid,ppid,pgid,stat,etime,command | grep -E "clice|node|vitest|Runner|pixi" | head -n 40',
                    `for p in ${pids}; do`,
                    '  if kill -0 "$p" 2>/dev/null; then',
                    '    echo "[diag-06-wd] === SAMPLE $p ==="',
                    '    sample "$p" 1 2>&1 | head -n 45',
                    "  else",
                    '    echo "[diag-06-wd] pid $p GONE"',
                    "  fi",
                    "done",
                    'echo "[diag-06-wd] === MASTER LOG ==="',
                    `tail -n 40 "${t.root}"/.clice/logs/*/master.log 2>&1 || true`,
                    'echo "[diag-06-wd] === END ==="',
                ].join("\n");
                watchdog = spawn("/bin/sh", ["-c", script], {
                    detached: true,
                    stdio: ["ignore", 2, 2],
                });
                watchdog.unref();
            }
            nested.stderr?.on("data", (chunk: Buffer) => {
                diag(`test2 nested stderr=${JSON.stringify(chunk.toString("utf8"))}`);
            });
            try {
                nestedPid = Number(await waitForLine(nested));
                diag(`test2 nested nestedPid=${String(nestedPid)}`);
                expect(Number.isInteger(nestedPid) && nestedPid > 0).toBe(true);
                expect((await s.indexing("status")).leases).toBe(2);
                const beforeDrop = s.indexingStates().length;
                nested.stdin?.end();
                expect(await waitForExit(nested)).toBe(0);
                diag("test2 nested exited");
                await s.waitIndexingState((st) => st.leases === 1, beforeDrop);
                diag("test2 nested lease dropped");
            } finally {
                if (watchdog?.pid !== undefined && watchdog.pid > 0) {
                    try {
                        process.kill(-watchdog.pid, "SIGKILL");
                    } catch {
                        // Already gone.
                    }
                }
                closePipes(nested);
                if (nested.exitCode === null && nested.signalCode === null) {
                    nested.kill("SIGKILL");
                    await waitForExit(nested);
                }
                if (nestedPid !== undefined && Number.isInteger(nestedPid) && nestedPid > 0) {
                    killPid(nestedPid);
                    await t.gone([nestedPid]);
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
            diag("test2 before holder SIGKILL");

            // Hard-kill lease holder: server observes EOF, releases lease, and resumes.
            const beforeKill = s.indexingStates().length;
            holder.kill("SIGKILL");
            await waitForExit(holder);
            diag("test2 holder exited after SIGKILL");
            await s.waitIndexingState((st) => !st.paused && st.leases === 0, beforeKill);
            diag("test2 lease released after SIGKILL");
            await s.indexed();
            diag("test2 reindexed after SIGKILL");
            await t.show("after kill", s.workspaceSymbols("after_kill"));
            diag("test2 showed after_kill");
        } finally {
            diag("test2 finally start");
            closePipes(holder);
            if (holder.exitCode === null && holder.signalCode === null) {
                holder.kill("SIGKILL");
                await waitForExit(holder);
            }
            if (innerPid !== undefined && Number.isInteger(innerPid) && innerPid > 0) {
                killPid(innerPid);
                await t.gone([innerPid]);
            }
            diag("test2 finally done");
        }
    },
);

test("clice index pause -- runs command directly when no server is running", async (t) => {
    diag(`test3 start worker=${String(process.pid)}`);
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
    diag("test3 done");
});
