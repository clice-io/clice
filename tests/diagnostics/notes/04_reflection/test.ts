import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await s.indexed();
    await t.show("main.cpp", s.diagnostics("main.cpp"), { parts: ["related"] });
    await t.show("discarded", s.definition(t.marker("discarded")));
    await t.show("published", s.definition(t.marker("published")));
    await t.show("publisher", s.definition(t.marker("publisher")));
    await t.show("status", s.definition(t.marker("status")));
    await t.show("inherited_id", s.definition(t.marker("inherited_id")));
    await t.show("target", s.definition(t.marker("target")));
});
