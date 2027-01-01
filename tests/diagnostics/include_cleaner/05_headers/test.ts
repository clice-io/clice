import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await s.indexed();
    await t.show("api.h", s.diagnostics("api.h"), { parts: ["tags"] });
    await t.show("fragment.h", s.diagnostics("fragment.h"), { parts: ["tags"] });
});
