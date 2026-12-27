import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"), { parts: ["tags"] });
    await t.show("generated/gen.cpp", s.diagnostics("generated/gen.cpp"), { parts: ["tags"] });
});
