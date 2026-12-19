import { test } from "@clice/tools/testing";

// Pins WarningsAsErrors and --warnings-as-errors: the CLI glob list is
// appended to .clang-tidy's WarningsAsErrors, matching clang-tidy.

test("from config", async (t) => {
    await t.cli("lint --jobs 2");
});

test("appended from cli", async (t) => {
    await t.cli("lint --jobs 2 --warnings-as-errors=modernize-*");
});

test("overridden from cli", async (t) => {
    await t.cli("lint --jobs 2 --warnings-as-errors=-bugprone-*");
});

test("all warnings from cli", async (t) => {
    t.disk.write(".clang-tidy", 'Checks: "-*,bugprone-integer-division,modernize-use-nullptr"\n');
    await t.cli("lint --jobs 2");
    await t.cli("lint --jobs 2 --warnings-as-errors *");
    await t.cli("lint --jobs 2 --warnings-as-errors=* --json");
});
