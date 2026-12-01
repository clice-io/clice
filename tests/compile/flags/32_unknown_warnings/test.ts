import { test } from "@clice/tools/testing";

// clang does not know the warnings of either file's job, which leave it:
// both compile clean.
test(async (t) => {
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show("driver.cpp", s.diagnostics("driver.cpp"));
});
