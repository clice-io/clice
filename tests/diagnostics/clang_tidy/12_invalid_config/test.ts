import { test } from "@clice/tools/testing";

// A .clang-tidy that does not parse runs no check, as `clice lint` refuses
// the file: the .clang-tidy says why where it does not parse, and the file
// it configures shows nothing of it.
test(async (t) => {
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});
