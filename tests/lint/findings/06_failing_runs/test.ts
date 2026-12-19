import { test } from "@clice/tools/testing";

// Warnings are reported and exit 0; only error diagnostics fail the run with 1,
// and fixing them returns 0.

test("warnings only", async (t) => {
    await t.cli("lint --jobs 2");
    await t.cli("lint --jobs 2 --json");
});

test("warnings as errors", async (t) => {
    t.disk.write(".clang-tidy", 'Checks: "-*,bugprone-integer-division"\nWarningsAsErrors: "*"\n');
    await t.cli("lint --jobs 2");
    await t.cli("lint --jobs 2 --json");
    t.disk.write("main.cpp", "int add(int a, int b) { return a + b; }\n");
    await t.cli("lint --jobs 2");
});
