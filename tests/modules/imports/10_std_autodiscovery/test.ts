import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { afterAll, expect } from "vitest";
import { test, type TestContext } from "@clice/tools/testing";

const tempDirs: string[] = [];

afterAll(() => {
    for (const dir of tempDirs) {
        fs.rmSync(dir, { recursive: true, force: true });
    }
    tempDirs.length = 0;
});

function writeFakeToolchain(
    withManifest: boolean,
    sysRoot?: string,
): { driver: string; stdSource: string } {
    // Driver script lives in an ASCII temp directory backed by Node so Windows
    // cmd.exe never mangles non-ASCII paths, `=` args, or `<NOT PRESENT>`.
    // When `sysRoot` is omitted, the fake sysroot stays outside the workspace
    // so catch-all rules never mistake stdlib files for workspace members.
    const rootDir = fs.mkdtempSync(path.join(os.tmpdir(), "clice-std-drv-"));
    tempDirs.push(rootDir);

    const sysBase = sysRoot ?? rootDir;
    const sysInclude = path.join(sysBase, "fake_sys", "c++", "v1");
    const modDir = path.join(sysBase, "fake_sys", "share", "libc++", "v1");
    const libDir = path.join(sysBase, "fake_sys", "lib");
    const binDir = path.join(rootDir, "bin");
    fs.mkdirSync(sysInclude, { recursive: true });
    fs.mkdirSync(modDir, { recursive: true });
    fs.mkdirSync(libDir, { recursive: true });
    fs.mkdirSync(binDir, { recursive: true });

    fs.writeFileSync(path.join(sysInclude, "__config"), "// fake libc++ marker\n");
    fs.writeFileSync(path.join(modDir, "std_helper.inc"), "#define STD_HELPER_VAL 10\n");
    const stdSource = path.join(modDir, "std.cppm");
    fs.writeFileSync(
        stdSource,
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
        return { driver, stdSource };
    }

    const driver = path.join(binDir, "clang++");
    fs.symlinkSync(scriptPath, driver);
    return { driver, stdSource };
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
    const { driver } = writeFakeToolchain(true, path.join(t.root, "toolchain"));
    t.disk.write("no_import.cpp", "namespace std {}\nvoid use() {\n    std::bo;\n}\n");
    writeDriverCdb(t, driver, [
        { file: "main.cpp", args: ["-std=c++23", "-Werror", "-fmodules-driver"] },
        { file: "no_import.cpp", args: ["-std=c++23"] },
    ]);
    const s = await t.start();
    expect(await s.errors("main.cpp")).toEqual([]);
    await s.indexed();

    await t.show("box", s.hover(t.at("main.cpp", "std::|box b;")));

    // Discovered `std` exports do not trigger auto-import `import std;` edits.
    s.open("no_import.cpp");
    await t.show("auto_import", s.completion(t.at("no_import.cpp", "std::bo|;")), {
        parts: ["edits"],
    });

    // Go-to-definition on `import |std;` lands in the discovered std.cppm.
    await t.show("std_def", s.definition(t.at("main.cpp", "import |std;")));
    await s.stop();

    // Cold read-write restart restores the persisted std shard via surviving
    // importers without eager startup discovery.
    const rw = await t.start();
    await rw.indexed();
    rw.open("main.cpp");
    await t.show("rw_def", rw.definition(t.at("main.cpp", "std::|box b;")));
    await rw.stop();

    // Readonly mode serves from the persisted index built with std.pcm (no AST).
    const ro = await t.start({
        config: { rules: [{ readonly: "on" }] },
    });
    await ro.indexed();
    ro.open("main.cpp");
    await t.show("ro_def", ro.definition(t.at("main.cpp", "std::|box b;")));
});

// Auto-discovery also triggers without -fmodules-driver, handles `import std.compat;`
// (transitively building `std`) and mixed flags, and invalidates PCMs on CDB reload.
test("without -fmodules-driver, std.compat, mixed flags and CDB reload", async (t) => {
    const { driver } = writeFakeToolchain(true);
    writeDriverCdb(t, driver, [
        { file: "main.cpp", args: ["-std=c++23", "-fno-exceptions"] },
        { file: "compat.cpp", args: ["-std=c++23"] },
    ]);
    const s = await t.start({ lastRule: { background_index: false } });
    expect(await s.errors("main.cpp")).toEqual([]);
    expect(await s.errors("compat.cpp")).toEqual([]);
    await t.show("compat", s.hover(t.at("compat.cpp", "|compat_answer()")));

    // Reloading CDB with incompatible flags (-fno-exceptions -> default exceptions)
    // invalidates the existing std PCM instead of reusing the obsolete build.
    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23"] }]);
    await s.poll("cdb");
    expect(await s.errors("main.cpp")).toEqual([]);
});

// An explicit `std.cppm` entry in compile_commands.json always wins over
// toolchain auto-discovery and never triggers `ambiguous-module`.
test("explicit CDB std takes precedence without ambiguous-module", async (t) => {
    const { driver, stdSource } = writeFakeToolchain(true, path.join(t.root, "toolchain"));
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
    expect(await s.diagnostics("main.cpp")).toEqual([]);

    // Removing the explicit CDB std entry falls back to toolchain discovery
    // and keeps `import std;` indexed for navigation even on a PCM cache hit.
    s.edit("main.cpp", { replace: "b.explicit_field", with: "b.value" });
    s.save("main.cpp");
    t.disk.write(
        "compile_commands.json",
        JSON.stringify(
            [
                {
                    directory: t.root,
                    file: stdSource,
                    arguments: [
                        driver,
                        "-std=c++23",
                        "-Wno-reserved-module-identifier",
                        "-I",
                        path.dirname(stdSource),
                        "-DFAKE_STD_LOCAL=42",
                        "-fsyntax-only",
                        stdSource,
                    ],
                },
                {
                    directory: t.root,
                    file: path.join(t.root, "main.cpp"),
                    arguments: [
                        driver,
                        "-std=c++23",
                        "-fmodules-driver",
                        "-fsyntax-only",
                        path.join(t.root, "main.cpp"),
                    ],
                },
            ],
            null,
            2,
        ),
    );
    await s.poll("cdb");
    expect(await s.errors("main.cpp")).toEqual([]);

    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] }]);
    await s.poll("cdb");
    expect(await s.errors("main.cpp")).toEqual([]);
    await t.show("fallback_def", s.definition(t.at("main.cpp", "import |std;")));

    // Adding an explicit CDB std provider after discovery supersedes the
    // toolchain-discovered std module immediately.
    s.edit("main.cpp", { replace: "b.value", with: "b.explicit_field" });
    s.save("main.cpp");
    writeDriverCdb(t, driver, [
        { file: "explicit_std.cppm", args: ["-std=c++23", "-Wno-reserved-module-identifier"] },
        { file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] },
    ]);
    await s.poll("cdb");
    expect(await s.diagnostics("main.cpp")).toEqual([]);
});

// Closed importers indexed against discovered `std` reindex against an explicit
// CDB provider added later — and back to discovered `std` if removed — even
// when neither the importer nor the displaced provider changed on disk.
test("closed importer reindexes when std provider changes", async (t) => {
    const { driver } = writeFakeToolchain(true, path.join(t.root, "toolchain"));
    t.disk.write(
        "explicit_std.cppm",
        [
            "export module std;",
            "export namespace std {",
            "struct explicit_box { int value = 1; };",
            "using box = explicit_box;",
            "}",
            "",
        ].join("\n"),
    );
    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] }]);
    const s = await t.start();
    await s.indexed();

    // Adding an explicit provider with a distinct underlying field symbol must
    // reindex closed `main.cpp` so references on `explicit_std.cppm` include it.
    writeDriverCdb(t, driver, [
        { file: "explicit_std.cppm", args: ["-std=c++23", "-Wno-reserved-module-identifier"] },
        { file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] },
    ]);
    await s.poll("cdb");
    await s.indexed();
    await t.show("explicit_refs", s.references(t.at("explicit_std.cppm", "int |value = 1;")));

    // Removing the explicit provider from CDB (while leaving it unchanged on
    // disk) must reindex closed `main.cpp` back against discovered `std.cppm`.
    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] }]);
    await s.poll("cdb");
    await s.indexed();
    await s.stop();

    const ro = await t.start({ config: { rules: [{ readonly: "on" }] } });
    await ro.indexed();
    ro.open("main.cpp");
    await t.show("closed_fallback_def", ro.definition(t.at("main.cpp", "b.|value;")));
});

// `import |` completion offers discovered `std` / `std.compat` per command
// without leaking one target's toolchain manifest to another target.
test("import completion offers toolchain std per command", async (t) => {
    const withManifest = writeFakeToolchain(true);
    const withoutManifest = writeFakeToolchain(false);
    t.disk.write("no_manifest.cpp", "import st\n");
    t.disk.write(
        "compile_commands.json",
        JSON.stringify(
            [
                {
                    directory: t.root,
                    file: path.join(t.root, "complete.cpp"),
                    arguments: [
                        withManifest.driver,
                        "-std=c++23",
                        "-fsyntax-only",
                        path.join(t.root, "complete.cpp"),
                    ],
                },
                {
                    directory: t.root,
                    file: path.join(t.root, "no_manifest.cpp"),
                    arguments: [
                        withoutManifest.driver,
                        "-std=c++23",
                        "-fsyntax-only",
                        path.join(t.root, "no_manifest.cpp"),
                    ],
                },
            ],
            null,
            2,
        ),
    );

    const s = await t.start({ lastRule: { background_index: false } });
    s.open("complete.cpp");
    await t.show("on", s.completion(t.at("complete.cpp", "import st|")));
    s.open("no_manifest.cpp");
    await t.show("off", s.completion(t.at("no_manifest.cpp", "import st|")));
});

// Single-file projects without compile_commands.json using `default_command`
// and catch-all `append` rules still synthesize clean `std` module commands.
test("single-file default_command without CDB", async (t) => {
    const { driver } = writeFakeToolchain(true);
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
    const { driver } = writeFakeToolchain(false);
    writeDriverCdb(t, driver, [{ file: "main.cpp", args: ["-std=c++23", "-fmodules-driver"] }]);
    const s = await t.start({ lastRule: { background_index: false } });
    await t.show("errors", s.errors("main.cpp"));
});
