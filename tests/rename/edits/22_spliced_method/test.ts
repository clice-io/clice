import { assert, expect } from "vitest";
import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await s.indexed();
    expect(await s.errors("amount.cppm")).toEqual([]);
    expect(await s.errors("main.cpp")).toEqual([]);
    for (const name of ["method", "bound", "selector"]) {
        await t.show(name, s.definition(t.marker(name)));
    }
    await t.show("prepare", s.prepareRename(t.marker("method")));
    for (const [name, replacement] of [
        ["call", "as_units"],
        ["selector", "conversion"],
    ] as const) {
        const open = await s.rename(t.marker(name), replacement);
        assert(open && "edits" in open);
        if (name === "call") {
            for (const splice of ["method", "bound"]) {
                expect(await s.rename(t.marker(splice), replacement)).toEqual(open);
            }
        }
        s.close("amount.cppm");
        const saved = s.rename(t.marker(name), replacement, { compile: true });
        await t.show(name + "Rename", saved);
        expect(await saved).toMatchObject({ edits: open.edits, errors: [] });
        expect(await s.errors("amount.cppm")).toEqual([]);
    }
});
