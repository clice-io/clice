import { test } from "@clice/tools/testing";

// Pins --fail-on: default and warning fail on any finding; error prints
// warnings as usual and exits 0 unless an error diagnostic is present, while
// failed translation units and invalid option values still exit 2.

test("warnings only", async (t) => {
    await t.cli("lint --jobs 2");
    await t.cli("lint --jobs 2 --fail-on=warning");
    await t.cli("lint --jobs 2 --fail-on=error");
    await t.cli("lint --jobs 2 --fail-on error");
    await t.cli("lint --jobs 2 --fail-on=error --json");
});

test("warnings as errors", async (t) => {
    t.disk.write(
        ".clang-tidy",
        'Checks: "-*,bugprone-integer-division,modernize-use-nullptr"\nWarningsAsErrors: "bugprone-*"\n',
    );
    await t.cli("lint --jobs 2 --fail-on=error");
    await t.cli("lint --jobs 2 --fail-on=error --json");
});

test("compiler error", async (t) => {
    t.disk.write("main.cpp", "int broken() {\n    return missing;\n}\n");
    await t.cli("lint --jobs 2 --fail-on=error");
});

test("werror compiler warning", async (t) => {
    t.disk.write("main.cpp", "int main() {\n    int unused;\n    return 0;\n}\n");
    t.disk.database({ "main.cpp": ["-Wunused-variable", "-Werror"] });
    await t.cli("lint --jobs 2 --fail-on=error");
});

test("failed unit with warnings only", async (t) => {
    t.disk.write("poison.cpp", "int poison() { return 1; }\n");
    t.disk.database({ "main.cpp": [], "poison.cpp": [] });
    await t.cli("lint --jobs 1 --fail-on=error", {
        crash: { request: "compileUnit", file: "poison.cpp" },
    });
    await t.cli("lint --jobs 1 --fail-on=error --json", {
        crash: { request: "compileUnit", file: "poison.cpp" },
    });
});

test("failed unit dominates error findings", async (t) => {
    t.disk.database({ "main.cpp": [], "ghost.cpp": [] });
    await t.cli("lint --jobs 2 --fail-on=error");
});

test("invalid value", async (t) => {
    await t.cli("lint --fail-on=bogus");
    await t.cli("lint --fail-on info");
});
