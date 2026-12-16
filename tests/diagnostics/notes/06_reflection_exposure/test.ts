import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await t.show("main.cppm", s.diagnostics("main.cppm"), { parts: ["related"] });
});
