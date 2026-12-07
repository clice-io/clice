import { expect } from "vitest";
import { answers, test } from "@clice/tools/testing";

answers("links in the header", async (a) => {
    await a.show("links", a.documentLinks("template.h"));
    await a.show("inc", a.hover(a.marker("inc")));
});

// Under -Wall -Werror, skipping function bodies in impl.h leaves static
// helpers unused. Those unconfirmed warnings must not outweigh template.h's
// missing-macro error and push it back to compiling alone.
test("the includer's context", async (t) => {
    const s = await t.start();
    expect(await s.errors("main.c")).toEqual([]);
    await t.show("diagnostics", s.diagnostics("template.h"));
    expect((await s.stats()).synthesizedContexts).toBe(1);
});
