import { test } from "@clice/tools/testing";

// The .clang-tidy that does not parse was saved with a byte order mark:
// its errors show at the places that do not parse in the text the editor
// shows.
test(async (t) => {
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});
