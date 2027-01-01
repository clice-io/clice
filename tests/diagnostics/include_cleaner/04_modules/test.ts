import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await t.show("demo.cppm", s.diagnostics("demo.cppm"), { parts: ["tags"] });
    await t.show("main.cpp", s.diagnostics("main.cpp"), { parts: ["tags"] });
});
