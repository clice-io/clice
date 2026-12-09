import * as path from "node:path";
import { expect } from "vitest";
import { test, type Serve, type TestContext } from "@clice/tools/testing";

function age(t: TestContext, file: string): void {
    t.disk.touch(file, new Date(Date.now() - 10_000));
}

function prepare(t: TestContext, args: string[]): void {
    for (const file of ["main.cpp", "one/pick.h", "two/pick.h"]) {
        age(t, file);
    }
    t.disk.database({ "main.cpp": args });
}

async function expectHits(s: Serve, hits: number): Promise<void> {
    await s.sync();
    expect((await s.stats()).quickScanHits).toBe(hits);
}

async function expectRestart(s: Serve, hits: number): Promise<void> {
    await s.restart();
    await expectHits(s, hits);
}

function expectLink(links: readonly { target: string }[], file: string): void {
    expect(links.map((link) => link.target)).toEqual([file]);
}

function canonical(file: string): string {
    return file.replaceAll("\\", "/").replace(/^[A-Z]:/, (drive) => drive.toLowerCase());
}

test("file changes rescan only their file", async (t) => {
    prepare(t, ["-Ione", "-Itwo"]);
    const s = await t.start({ lastRule: { background_index: false } });
    await expectHits(s, 0);
    await expectRestart(s, 2);

    age(t, "one/pick.h");
    await expectRestart(s, 1);
    await expectRestart(s, 2);

    t.disk.edit("one/pick.h", { after: "#pragma once", insert: "// edited" });
    age(t, "one/pick.h");
    await expectRestart(s, 1);

    t.disk.rm("one/pick.h");
    await expectRestart(s, 1);
    s.open("main.cpp");
    expectLink(await s.documentLinks("main.cpp"), "two/pick.h");

    t.disk.write("one/pick.h", "#pragma once\n\nconstexpr int choice = 3;\n");
    age(t, "one/pick.h");
    s.close("main.cpp");
    await expectRestart(s, 1);
    const graph = JSON.parse((await t.cli("scan --json")).stdout) as {
        files: { source: boolean; includes: string[] }[];
    };
    const main = graph.files.find((file) => file.source);
    expect(main?.includes.map(canonical)).toEqual([canonical(path.join(t.root, "one/pick.h"))]);
    await expectRestart(s, 2);
});

test("committed scans survive a kill", async (t) => {
    prepare(t, ["-Ione", "-Itwo"]);
    const s = await t.start();
    await expectHits(s, 0);
    await s.indexed();
    await s.kill();

    await s.start();
    await expectHits(s, 2);
});

test("database changes reuse scans and resolve again", async (t) => {
    prepare(t, ["-Ione", "-Itwo"]);
    const s = await t.start({ lastRule: { background_index: false } });
    await expectHits(s, 0);
    await expectRestart(s, 2);
    s.open("main.cpp");
    expectLink(await s.documentLinks("main.cpp"), "one/pick.h");

    t.disk.database({ "main.cpp": ["-Itwo", "-Ione"] });
    await expectRestart(s, 1);
    s.open("main.cpp");
    expectLink(await s.documentLinks("main.cpp"), "two/pick.h");
    await expectRestart(s, 2);
});
