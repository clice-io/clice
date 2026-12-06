import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { expect, onTestFinished } from "vitest";
import { test, type TestContext } from "@clice/tools/testing";

function writeFakeToolchain(withManifest: boolean): string {
    // Placed outside the workspace root in an ASCII temp directory and backed by
    // Node so Windows cmd.exe never mangles non-ASCII paths, `=` args, or `<NOT PRESENT>`,
    // and project-wide rules never mistake external stdlib files for workspace members.
    const rootDir = fs.mkdtempSync(path.join(os.tmpdir(), "clice-std-drv-"));
    onTestFinished(() => {
        fs.rmSync(rootDir, { recursive: true, force: true });
    });

    const sysInclude = path.join(rootDir, "fake_sys", "c++", "v1");
    const modDir = path.join(rootDir, "fake_sys", "share", "libc++", "v1");
    const libDir = path.join(rootDir, "fake_sys", "lib");
    const binDir = path.join(rootDir, "bin");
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

    const configPath = path.join(binDir, "config.json");
    fs.writeFileSync(
        configPath,
        JSON.stringify({
            sysInclude,
            manifestOutput: withManifest ? manifestPath : "<NOT PRESENT>",
        }),
    );

    const scriptPath = path.join(binDir, "driver.mjs");
    fs.writeFileSync(
        scriptPath,
        [
            `#!${process.execPath}`,
            'import { spawnSync } from "node:child_process";',
            'import * as fs from "node:fs";',
            'import * as path from "node:path";',
            'const cfg = JSON.parse(fs.readFileSync(path.join(import.meta.dirname, "config.json"), "utf8"));',
            "const args = process.argv.slice(2);",
            'if (args.includes("-print-library-module-manifest-path")) {',
            "    process.stdout.write(cfg.manifestOutput + '\\n');",
            "    process.exit(0);",
            "}",
            'if (args.includes("-print-file-name=libc++.modules.json")) {',
            "    process.stdout.write('libc++.modules.json\\n');",
            "    process.exit(0);",
            "}",
            'const res = spawnSync("clang++", ["-nostdinc", "-nostdinc++", "-Wno-unused-command-line-argument", "-isystem", cfg.sysInclude, ...args], { stdio: "inherit" });',
            "process.exit(res.status ?? 1);",
            "",
        ].join("\n"),
    );
    fs.chmodSync(scriptPath, 0o755);

    if (process.platform === "win32") {
        const driver = path.join(binDir, "clang++.cmd");
        fs.writeFileSync(driver, `@echo off\r\n"${process.execPath}" "%~dp0driver.mjs" %*\r\n`);
        return driver;
    }

    const driver = path.join(binDir, "clang++");
    fs.symlinkSync(scriptPath, driver);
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
    t.disk.write("compile_commands.json", JSON.stringify(cdb, null, 2));
}

// #1203: -fmodules-driver in compile_commands.json without an explicit std.cppm
// entry automatically discovers, builds, and indexes `std` from the toolchain manifest.
test("with -fmodules-driver and index navigation", async (t) => {
    const driver = writeFakeToolchain(true);
    writeDriverCdb(t, driver, [
        { file: "main.cpp", args: ["-std=c++23", "-Werror", "-fmodules-driver"] },
    ]);
    const s = await t.start();
    expect(await s.errors("main.cpp")).toEqual([]);
    await s.indexed();

    const box = t.at("main.cpp", "std::|box b;");
    const hover = await s.hover(box);
    expect(hover).not.toBeNull();
    expect(hover?.text).toContain("box");

    // Go-to-definition on `import |std;` lands in the discovered std.cppm.
    const stdDef = await s.definition(t.at("main.cpp", "import |std;"));
    expect(
        stdDef.some((loc) => loc.path.replaceAll("\\", "/").endsWith("share/libc++/v1/std.cppm")),
    ).toBe(true);
    await s.stop();

    // Readonly mode serves from the persisted index built with std.pcm (no AST).
    const ro = await t.start({
        config: { rules: [{ readonly: "on" }] },
    });
    await ro.indexed();
    ro.open("main.cpp");
    const roDef = await ro.definition(t.at("main.cpp", "std::|box b;"));
    expect(
        roDef.some((loc) => loc.path.replaceAll("\\", "/").endsWith("share/libc++/v1/std.cppm")),
    ).toBe(true);
});

// Auto-discovery also triggers without -fmodules-driver, handles `import std.compat;`
// (transitively building `std`) and mixed flags, and invalidates PCMs on CDB reload.
test("without -fmodules-driver, std.compat, mixed flags and CDB reload", async (t) => {
    const driver = writeFakeToolchain(true);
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

    // Reloading CDB with incompatible flags (-fno-exceptions -> default exceptions)
    // invalidates the existing std PCM instead of reusing the obsolete build.
    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23"] }]);
    await s.poll("cdb");
    expect(await s.errors("main.cpp")).toEqual([]);
});

// An explicit `std.cppm` entry in compile_commands.json always wins over
// toolchain auto-discovery and never triggers `ambiguous-module`.
test("explicit CDB std takes precedence without ambiguous-module", async (t) => {
    const driver = writeFakeToolchain(true);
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
    const driver = writeFakeToolchain(true);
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
    const driver = writeFakeToolchain(true);
    const s = await t.start({
        config: {
            rules: [
                {
                    default_command: [driver, "-std=c++23"],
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
    const driver = writeFakeToolchain(false);
    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] }]);
    const s = await t.start({ lastRule: { background_index: false } });
    const errors = await s.errors("main.cpp");
    expect(errors.map((e) => e.code)).toContain("module-std-missing");
});
