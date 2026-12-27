import { expect } from "vitest";
import { test } from "@clice/tools/testing";

test("two entry spellings keep distinct contexts", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.database({
        "real/a.cc": ["-I."],
        "link/a.cc": ["-I."],
    });

    const s = await t.start();
    // Opening link/a.cc selects the entry spelled link/a.cc (resolving link/macros.h).
    s.open("link/a.cc");
    expect(await s.errors("link/a.cc")).toEqual([]);
    await t.show("link_hover", s.hover(t.at("link/a.cc", "return |VARIANT")));
    await t.show("link_def", s.definition(t.at("link/a.cc", "return |VARIANT")));

    await t.show("contexts", s.contexts("link/a.cc"));
    const contexts = await s.contexts("link/a.cc");
    const realEntry = contexts.contexts.find((item) => item.label === "real/a.cc");
    expect(realEntry?.commandHash).toBeDefined();
    if (realEntry?.commandHash === undefined) {
        throw new Error("expected real/a.cc context entry with commandHash");
    }

    // Switching to real/a.cc recompiles under real/a.cc (resolving real/macros.h).
    await s.switchContext("link/a.cc", "link/a.cc", { commandHash: realEntry.commandHash });
    expect(await s.errors("link/a.cc")).toEqual([]);
    await t.show("real_hover", s.hover(t.at("link/a.cc", "return |VARIANT")));
    await t.show("real_def", s.definition(t.at("link/a.cc", "return |VARIANT")));
});

test("symlinked header synthesizes with reached spelling", async (t) => {
    t.disk.symlink("hdr_virtual/pub.h", "hdr_real/pub.h");
    t.disk.database({
        "hdr_host.cc": ["-Ihdr_virtual"],
    });

    const s = await t.start();
    await s.indexed();
    // Opening the canonical header forces synthesis (HostCtx comes from
    // hdr_host.cc) and must compile under hdr_virtual/pub.h so relative
    // #include "sibling.h" picks hdr_virtual/sibling.h (99) over
    // hdr_real/sibling.h (1).
    s.open("hdr_real/pub.h");
    expect(await s.errors("hdr_real/pub.h")).toEqual([]);
    await t.show("header_hover", s.hover(t.at("hdr_real/pub.h", "c.v + |SIBLING")));
});
