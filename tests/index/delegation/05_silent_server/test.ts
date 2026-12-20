import { test } from "@clice/tools/testing";

const SILENT = "the clice server \\(pid \\d+\\) does not answer";

// A server holding the lock that does not answer — stopped, here, as a hung
// one would be — is given a few seconds: then `--fresh` answers from the
// index as it was saved, and `clice index` gives up.
test(
    "a stopped server",
    { except: { win32: "Windows has no SIGSTOP to send a process" }, errors: [SILENT] },
    async (t) => {
        // Isolate the SIGSTOPped server in its own POSIX session: on macOS CI
        // runners, job steps share a process group with Runner.Worker and
        // Runner.Listener, so a stopped process in that group alongside a
        // concurrent test reparenting a child can trigger an orphaned-group
        // SIGHUP+SIGCONT that kills the runner stack
        // (actions/runner-images#14833, dotnet/runtime#131944).
        const s = await t.start({ detached: true });
        await s.indexed();
        await t.cli("index");
        const pid = s.client.child.pid;
        if (pid === undefined || pid <= 0) {
            throw new Error(`expected positive server pid, got ${String(pid)}`);
        }
        process.kill(pid, "SIGSTOP");
        try {
            const env = { CLICE_TEST_CONTROL_WAIT_MS: "500" };
            await t.cli("query symbol-search compute --fresh", { env });
            await t.cli("index", { env });
        } finally {
            process.kill(pid, "SIGCONT");
        }
    },
);
