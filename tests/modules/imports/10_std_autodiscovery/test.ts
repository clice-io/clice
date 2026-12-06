import * as fs from "node:fs";
import * as path from "node:path";
import { expect } from "vitest";
import { test, type TestContext } from "@clice/tools/testing";

function writeFakeToolchain(t: TestContext, withManifest: boolean): string {
    const sysInclude = path.join(t.root, "fake_sys", "c++", "v1");
    const modDir = path.join(t.root, "fake_sys", "share", "libc++", "v1");
    const libDir = path.join(t.root, "fake_sys", "lib");
    const binDir = path.join(t.root, "fake_bin");
    fs.mkdirSync(sysInclude, { recursive: true });
    fs.mkdirSync(modDir, { recursive: true });
    fs.mkdirSync(libDir, { recursive: true });
    fs.mkdirSync(binDir, { recursive: true });

    fs.writeFileSync(path.join(sysInclude, "__config"), "// fake libc++ marker\n");
    fs.writeFileSync(path.join(modDir, "std_helper.inc"), "#define STD_HELPER_VAL 10\n");
    fs.writeFileSync(
        path.join(modDir, "std.cppm"),
        [
            "module;",
            '#include "std_helper.inc"',
            "export module std;",
            "export namespace std {",
            "struct box {",
            "    int value = FAKE_STD_LOCAL + STD_HELPER_VAL;",
            "};",
            "}",
            "",
        ].join("\n"),
    );
    fs.writeFileSync(
        path.join(modDir, "std.compat.cppm"),
        [
            "export module std.compat;",
            "export import std;",
            "export int compat_answer() { return std::box{}.value; }",
            "",
        ].join("\n"),
    );

    const manifestPath = path.join(libDir, "libc++.modules.json");
    if (withManifest) {
        fs.writeFileSync(
            manifestPath,
            JSON.stringify(
                {
                    version: 1,
                    revision: 1,
                    modules: [
                        {
                            "logical-name": "std",
                            "source-path": "../share/libc++/v1/std.cppm",
                            "is-std-library": true,
                            "local-arguments": {
                                "system-include-directories": ["../share/libc++/v1"],
                                definitions: [{ name: "FAKE_STD_LOCAL", value: "42" }],
                            },
                        },
                        {
                            "logical-name": "std.compat",
                            "source-path": "../share/libc++/v1/std.compat.cppm",
                            "is-std-library": true,
                            "local-arguments": {
                                "system-include-directories": ["../share/libc++/v1"],
                            },
                        },
                    ],
                },
                null,
                2,
            ),
        );
    }

    if (process.platform === "win32") {
        const driver = path.join(binDir, "clang++.cmd");
        const manifestOutput = withManifest ? manifestPath : "<NOT PRESENT>";
        fs.writeFileSync(
            driver,
            [
                "@echo off",
                "for %%A in (%*) do (",
                '  if "%%~A"=="-print-library-module-manifest-path" (',
                `    echo ${manifestOutput}`,
                "    exit /b 0",
                "  )",
                '  if "%%~A"=="-print-file-name=libc++.modules.json" (',
                "    echo libc++.modules.json",
                "    exit /b 0",
                "  )",
                ")",
                `clang++ -isystem "${sysInclude}" %*`,
                "",
            ].join("\r\n"),
        );
        return driver;
    }

    const driver = path.join(binDir, "clang++");
    const manifestOutput = withManifest ? manifestPath : "<NOT PRESENT>";
    fs.writeFileSync(
        driver,
        [
            "#!/bin/sh",
            'for arg in "$@"; do',
            '  case "$arg" in',
            "    -print-library-module-manifest-path)",
            `      printf '%s\\n' '${manifestOutput}'`,
            "      exit 0",
            "      ;;",
            "    -print-file-name=libc++.modules.json)",
            "      printf 'libc++.modules.json\\n'",
            "      exit 0",
            "      ;;",
            "  esac",
            "done",
            `exec clang++ -isystem '${sysInclude}' "$@"`,
            "",
        ].join("\n"),
    );
    fs.chmodSync(driver, 0o755);
    return driver;
}

function writeDriverCdb(
    t: TestContext,
    driver: string,
    entries: { file: string; args: string[] }[],
): void {
    const cdb = entries.map((entry) => {
        const file = path.join(t.root, entry.file);
        return {
            directory: t.root,
            file,
            arguments: [driver, ...entry.args, "-fsyntax-only", file],
        };
    });
    fs.writeFileSync(path.join(t.root, "compile_commands.json"), JSON.stringify(cdb, null, 2));
}

// #1203: -fmodules-driver in compile_commands.json without an explicit std.cppm
// entry automatically discovers and builds `std` from the toolchain manifest.
test("with -fmodules-driver", async (t) => {
    const driver = writeFakeToolchain(t, true);
    writeDriverCdb(t, driver, [
        { file: "main.cpp", args: ["-std=c++23", "-Werror", "-fmodules-driver"] },
    ]);
    const s = await t.start({ lastRule: { background_index: false } });
    expect(await s.errors("main.cpp")).toEqual([]);
    const box = t.at("main.cpp", "std::|box b;");
    const hover = await s.hover(box);
    expect(hover).not.toBeNull();
    expect(hover?.text).toContain("box");
});

// Auto-discovery also triggers without -fmodules-driver, and handles
// `import std.compat;` (transitively building `std`) as well as mixed flags.
test("without -fmodules-driver, std.compat and mixed flags", async (t) => {
    const driver = writeFakeToolchain(t, true);
    writeDriverCdb(t, driver, [
        { file: "main.cpp", args: ["-std=c++23", "-fno-exceptions"] },
        { file: "compat.cpp", args: ["-std=c++23"] },
    ]);
    const s = await t.start({ lastRule: { background_index: false } });
    expect(await s.errors("main.cpp")).toEqual([]);
    expect(await s.errors("compat.cpp")).toEqual([]);
    const compat = t.at("compat.cpp", "|compat_answer()");
    const hover = await s.hover(compat);
    expect(hover).not.toBeNull();
    expect(hover?.text).toContain("compat_answer");
});

// An explicit `std.cppm` entry in compile_commands.json always wins over
// toolchain auto-discovery and never triggers `ambiguous-module`.
test("explicit CDB std takes precedence without ambiguous-module", async (t) => {
    const driver = writeFakeToolchain(t, true);
    t.disk.write(
        "explicit_std.cppm",
        "export module std;\nexport namespace std { struct box { int explicit_field = 1; }; }\n",
    );
    t.disk.edit("main.cpp", { replace: "b.value", with: "b.explicit_field" });
    writeDriverCdb(t, driver, [
        { file: "explicit_std.cppm", args: ["-std=c++23", "-Wno-reserved-module-identifier"] },
        { file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] },
    ]);
    const s = await t.start({ lastRule: { background_index: false } });
    const diags = await s.diagnostics("main.cpp");
    expect(diags.filter((d) => d.code === "ambiguous-module")).toEqual([]);
    expect(await s.errors("main.cpp")).toEqual([]);
});

// `import |` completion offers discovered `std` / `std.compat` by default and
// omits them when `code_completion.std_modules = false`.
test("import completion respects code_completion.std_modules", async (t) => {
    const driver = writeFakeToolchain(t, true);
    writeDriverCdb(t, driver, [{ file: "complete.cpp", args: ["-std=c++23"] }]);

    const on = await t.start({ lastRule: { background_index: false } });
    on.open("complete.cpp");
    const labelsOn = (await on.completion(t.at("complete.cpp", "import st|"))).items.map(
        (i) => i.label,
    );
    expect(labelsOn).toContain("std");
    expect(labelsOn).toContain("std.compat");
    await on.stop();

    const off = await t.start({
        lastRule: { background_index: false },
        config: { code_completion: { std_modules: false } },
    });
    off.open("complete.cpp");
    const labelsOff = (await off.completion(t.at("complete.cpp", "import st|"))).items.map(
        (i) => i.label,
    );
    expect(labelsOff).not.toContain("std");
    expect(labelsOff).not.toContain("std.compat");
});

// Single-file projects without compile_commands.json using `default_command`
// and catch-all `append` rules still synthesize clean `std` module commands.
test("single-file default_command without CDB", async (t) => {
    const driver = writeFakeToolchain(t, true);
    const s = await t.start({
        config: {
            rules: [
                {
                    patterns: ["main.cpp"],
                    default_command: [driver, "-std=c++23"],
                },
                {
                    append: ["-Werror"],
                    background_index: false,
                },
            ],
        },
    });
    expect(await s.errors("main.cpp")).toEqual([]);
});

// When the toolchain has no manifest, `module-std-missing` is still reported.
test("missing manifest reports module-std-missing", async (t) => {
    const driver = writeFakeToolchain(t, false);
    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] }]);
    const s = await t.start({ lastRule: { background_index: false } });
    const errors = await s.errors("main.cpp");
    expect(errors.map((e) => e.code)).toContain("module-std-missing");
});
