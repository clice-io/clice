import { expect } from "vitest";
import { answers, test } from "@clice/tools/testing";

answers("links in the header", async (a) => {
    await a.show("links", a.documentLinks("template.h"));
    await a.show("inc", a.hover(a.marker("inc")));
});

// Under -Wall -Wundef -Werror, warnings raised outside the focus file (such as
// unused static helpers in impl.h when bodies are skipped) must not push
// template.h back to compiling alone, while a -Werror warning in the focus
// file itself (guarded.h's #if HOST_FLAG past the preamble) still triggers its
// host's context.
test("the includer's context", async (t) => {
    const s = await t.start();
    expect(await s.errors("main.c")).toEqual([]);
    await t.show("template.h", s.diagnostics("template.h"));
    await t.show("guarded.h", s.diagnostics("guarded.h"));
    expect((await s.stats()).synthesizedContexts).toBe(2);
});
