/// C++20 modules: GCC's and MSVC's, one a package installed for clang
/// to import, and `import std` from each standard library.

import * as os from "node:os";
import * as path from "node:path";
import { REPO_ROOT } from "@clice/tools/repo";
import type { Answer, Scenario } from "@clice/tools/compat/scenario";
import { BOTH, cmake, cmakeNinja, CONDA, MSYS2_CLANG } from "./shared.ts";

const XCLANG = path.join(REPO_ROOT, ".pixi", "envs", "toolchains", "opt", "xclang", "bin");

/// CMake 4.5, the first whose `import std` needs no experimental gate,
/// installed by the CI in the home directory.
const CMAKE_45 = path.join(
    os.homedir(),
    "cmake-4.5",
    "bin",
    process.platform === "win32" ? "cmake.exe" : "cmake",
);

const MIXED_STD_ANSWERS: Record<string, Answer[]> = {
    "std/mixed.cpp": [
        { at: "sort(", hover: "sort" },
        { at: "values.front", offset: 7, completion: "front" },
    ],
    "std/use_compat.cpp": [{ at: "strlen", definition: "string.h" }],
};

/// What the editor answers in the units importing `std`, under every
/// standard library: a name of the library leads into its headers, the
/// project's own into its module's partition and implementation unit, from
/// another target.
const STD_ANSWERS: Record<string, Answer[]> = {
    "std/use_shapes.cpp": [
        { at: "vector<compat", definition: "vector" },
        { at: "Circle>", definition: "std/geometry.cppm" },
        { at: "grow(", definition: "std/shapes.cpp" },
        { at: "describe(", hover: "compat" },
    ],
    "std/shapes.cpp": [
        { at: "area()", hover: "compat::Circle" },
        { at: "format(", definition: "format" },
    ],
    "std/geometry.cppm": [{ at: "pi *", hover: "std::numbers" }],
    ...MIXED_STD_ANSWERS,
};

/// A CMake 4.5 build of the project with its units importing `std`, and
/// the units `options` add: clice builds the standard library's module
/// from its database entries. The units are checked by the lint and the
/// editor's answers alone.
function importStd(
    name: string,
    platforms: NodeJS.Platform[],
    cc: string,
    cxx: string,
    options: { msvc?: boolean; extra?: string[]; answers?: Record<string, Answer[]> } = {},
): Scenario {
    return {
        name,
        platforms,
        msvc: options.msvc === true,
        requires: [CMAKE_45, "ninja", cc, cxx],
        build: [
            [
                CMAKE_45,
                "-S",
                ".",
                "-B",
                "build",
                "-G",
                "Ninja",
                `-DCMAKE_C_COMPILER=${cc}`,
                `-DCMAKE_CXX_COMPILER=${cxx}`,
                "-DCOMPAT_IMPORT_STD=ON",
                ...(options.extra ?? []),
            ],
            [CMAKE_45, "--build", "build"],
        ],
        files: BOTH,
        answers: { ...STD_ANSWERS, ...options.answers },
    };
}

export const SCENARIOS: Scenario[] = [
    {
        // GCC 15 spells C++20 modules -fmodules, which to clang would mean
        // its header modules.
        name: "make bear conda gcc modules",
        platforms: ["linux"],
        requires: ["bear", "make", `${CONDA}/x86_64-conda-linux-gnu-g++`],
        build: [
            [
                "bear",
                "--",
                "make",
                "build/main.o",
                `CXX=${CONDA}/x86_64-conda-linux-gnu-g++`,
                "CXXFLAGS=-std=c++20 -fmodules",
            ],
        ],
        files: { "src/main.cpp": { recorded: [["-fmodules"]], excludes: ["-fmodules"] } },
    },
    {
        // CMake scans GCC's module units and hands each its own module
        // mapper, a file of the unit that every command must leave out,
        // with GCC's dependency format; clice builds the module itself.
        name: "cmake ninja conda gcc modules",
        platforms: ["linux"],
        requires: [
            "cmake",
            "ninja",
            `${CONDA}/x86_64-conda-linux-gnu-gcc`,
            `${CONDA}/x86_64-conda-linux-gnu-g++`,
        ],
        build: cmake(
            "Ninja",
            `${CONDA}/x86_64-conda-linux-gnu-gcc`,
            `${CONDA}/x86_64-conda-linux-gnu-g++`,
            "-DCOMPAT_MODULES=ON",
        ),
        files: {
            "src/greeting.cppm": {
                recorded: [
                    ["-fmodules-ts"],
                    ["-fmodule-mapper=CMakeFiles/compat_modules.dir/src/greeting.cppm.o.modmap"],
                    ["-fdeps-format=p1689r5"],
                ],
                excludes: ["-fmodules-ts", "-fdeps-format=p1689r5"],
            },
            "src/use_greeting.cpp": {
                recorded: [
                    ["-fmodule-mapper=CMakeFiles/compat_modules.dir/src/use_greeting.cpp.o.modmap"],
                ],
                excludes: ["-fmodules-ts", "-fdeps-format=p1689r5"],
            },
        },
    },
    {
        // CMake hands each of cl's module units a response file of its own
        // (its modmap): what the unit is, the interface it writes and those
        // it reads, none of which the command clice compiles keeps; clice
        // builds the module itself.
        ...cmakeNinja("cmake ninja msvc modules", ["win32"], "cl", "cl", {
            msvc: true,
            extra: ["-DCOMPAT_MODULES=ON"],
        }),
        files: {
            "src/greeting.cppm": {
                excludes: ["-interface", "-ifcOutput", "-reference", "/reference"],
            },
            "src/use_greeting.cpp": { excludes: ["-reference", "/reference"] },
        },
    },
    {
        // A module of a package installed outside the project and found by
        // find_package: CMake builds its BMI in a target of its own, whose
        // entry (`--precompile`, with the module's options in a modmap)
        // CMake 4.5 is the first to write. That entry provides the module
        // to its importer, and the installed source compiles under it, its
        // include directory with it.
        name: "cmake ninja clang installed module",
        platforms: ["linux"],
        requires: [CMAKE_45, "ninja", "/usr/bin/clang-18", "/usr/bin/clang++-18"],
        build: [
            [
                CMAKE_45,
                "-S",
                "package",
                "-B",
                "../package-build",
                "-G",
                "Ninja",
                "-DCMAKE_CXX_COMPILER=/usr/bin/clang++-18",
            ],
            [CMAKE_45, "--build", "../package-build"],
            [CMAKE_45, "--install", "../package-build", "--prefix", "../installed"],
            [
                CMAKE_45,
                "-S",
                ".",
                "-B",
                "build",
                "-G",
                "Ninja",
                "-DCMAKE_C_COMPILER=/usr/bin/clang-18",
                "-DCMAKE_CXX_COMPILER=/usr/bin/clang++-18",
                "-DCMAKE_PREFIX_PATH=../installed",
                "-DCOMPAT_PACKAGE=ON",
            ],
            [CMAKE_45, "--build", "build"],
        ],
        files: {
            ...BOTH,
            "src/use_package.cpp": {},
            "../installed/modules/package.cppm": { recorded: [["--precompile"]] },
        },
        answers: {
            "src/use_package.cpp": [
                { at: "packaged()", definition: "installed/modules/package.cppm" },
            ],
            "../installed/modules/package.cppm": [
                { at: "base()", definition: "compat_package/detail.h" },
                { at: "base()", hover: "compat::detail" },
                { at: "detail::", offset: 8, completion: "base" },
            ],
        },
    },
    // `import std` from GCC 15's libstdc++.
    importStd(
        "cmake ninja conda gcc import std",
        ["linux"],
        `${CONDA}/x86_64-conda-linux-gnu-gcc`,
        `${CONDA}/x86_64-conda-linux-gnu-g++`,
    ),
    // A second importer built with -pthread, for which CMake builds `std`
    // again: an importer reads the build of its own language options
    // (#588).
    importStd(
        "cmake ninja conda gcc import std, two option sets",
        ["linux"],
        `${CONDA}/x86_64-conda-linux-gnu-gcc`,
        `${CONDA}/x86_64-conda-linux-gnu-g++`,
        { extra: ["-DCOMPAT_STD_PTHREAD=ON"] },
    ),
    // `import std` from the distribution's libc++, whose module sources
    // its libc++-dev package installs.
    importStd(
        "cmake ninja clang libc++ import std",
        ["linux"],
        "/usr/bin/clang-18",
        "/usr/bin/clang++-18",
        {
            extra: ["-DCMAKE_CXX_FLAGS=-stdlib=libc++"],
        },
    ),
    // `import std` from MSVC's STL, and a target precompiling a header for
    // its module unit and its importer alike (#1078).
    importStd("cmake ninja msvc import std", ["win32"], "cl", "cl", {
        msvc: true,
        extra: ["-DCOMPAT_STD_PCH=ON"],
        answers: {
            "std/pch_unit.cppm": [{ at: "vector<int>", definition: "vector" }],
            "std/pch_user.cpp": [{ at: "pch_unit()", definition: "std/pch_unit.cppm" }],
        },
    }),
    // `import std` from the libc++ of a clang targeting windows-gnu, as
    // LLVM-MinGW's builds write it.
    importStd(
        "cmake ninja msys2 clang import std",
        ["win32"],
        `${MSYS2_CLANG}/clang.exe`,
        `${MSYS2_CLANG}/clang++.exe`,
    ),
    // #1203: `-fmodules-driver` builds `std` and `std.compat` behind the
    // driver without writing their sources to compile_commands.json; clice
    // discovers them from xclang's libc++.modules.json manifest.
    {
        name: "make bear xclang -fmodules-driver import std",
        platforms: ["linux"],
        requires: ["bear", "make", `${XCLANG}/clang`, `${XCLANG}/clang++`],
        build: [
            [
                "bear",
                "--",
                "make",
                "std",
                `CC=${XCLANG}/clang`,
                `CXX=${XCLANG}/clang++`,
                "CXXFLAGS=-std=c++23 -fmodules-driver",
            ],
        ],
        files: {
            ...BOTH,
            "std/mixed.cpp": {
                recorded: [["-fmodules-driver"]],
                excludes: ["-fmodules-driver"],
            },
            "std/use_compat.cpp": {
                recorded: [["-fmodules-driver"]],
                excludes: ["-fmodules-driver"],
            },
        },
        answers: MIXED_STD_ANSWERS,
    },
    // GCC 15's `import std` and `import std.compat` when `gcm.cache` was
    // prebuilt outside the recorded build, so compile_commands.json lists no
    // `bits/std.cc` entry; clice discovers libstdc++.modules.json from g++.
    {
        name: "make bear conda gcc -fmodules import std",
        platforms: ["linux"],
        requires: [
            "bear",
            "make",
            `${CONDA}/x86_64-conda-linux-gnu-gcc`,
            `${CONDA}/x86_64-conda-linux-gnu-g++`,
        ],
        build: [
            [
                `${CONDA}/x86_64-conda-linux-gnu-g++`,
                "-std=c++23",
                "-fmodules",
                "-fmodule-only",
                "-c",
                "-fsearch-include-path",
                "bits/std.cc",
                "bits/std.compat.cc",
            ],
            [
                "bear",
                "--",
                "make",
                "std",
                `CC=${CONDA}/x86_64-conda-linux-gnu-gcc`,
                `CXX=${CONDA}/x86_64-conda-linux-gnu-g++`,
                "CXXFLAGS=-std=c++23 -fmodules",
            ],
        ],
        files: {
            ...BOTH,
            "std/mixed.cpp": { recorded: [["-fmodules"]], excludes: ["-fmodules"] },
            "std/use_compat.cpp": { recorded: [["-fmodules"]], excludes: ["-fmodules"] },
        },
        answers: MIXED_STD_ANSWERS,
    },
    // MSVC's `import std` and `import std.compat` when compile_commands.json
    // omits the toolset's `std.ixx` / `std.compat.ixx` entries; clice
    // discovers `<VCToolsInstallDir>/modules/modules.json`.
    {
        name: "cmake ninja msvc import std without std entry",
        platforms: ["win32"],
        msvc: true,
        requires: [CMAKE_45, "ninja", "cl", "node"],
        build: [
            [
                CMAKE_45,
                "-S",
                ".",
                "-B",
                "build",
                "-G",
                "Ninja",
                "-DCMAKE_C_COMPILER=cl",
                "-DCMAKE_CXX_COMPILER=cl",
                "-DCOMPAT_IMPORT_STD=ON",
            ],
            [CMAKE_45, "--build", "build"],
            [
                "node",
                "-e",
                "const fs = require('node:fs'); const p = 'build/compile_commands.json'; " +
                    "const db = JSON.parse(fs.readFileSync(p, 'utf8')); " +
                    "fs.writeFileSync(p, JSON.stringify(db.filter(e => !/std(\\.compat)?\\.ixx$/i.test(e.file)), null, 2));",
            ],
        ],
        files: BOTH,
        answers: STD_ANSWERS,
    },
];
