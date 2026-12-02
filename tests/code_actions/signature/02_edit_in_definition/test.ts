import { test } from "@clice/tools/testing";

// The definition is edited: its parameter renamed, which its body's uses
// follow, and retyped; the header's declaration takes both.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("area.cpp");
    await s.indexed();
    s.edit("area.cpp", { replace: "int area(int width,", with: "int area(long w," });
    await s.diagnostics("area.cpp");
    const at = t.at("area.cpp", "int |area(");
    await t.show(
        "changed",
        s.codeActions(at, { only: ["refactor.rewrite.changeSignature"] }),
    );
    await t.show("applied", s.applyAction(at, "Apply the new signature of 'area' everywhere"));
    // The others compile against the saved file.
    s.save("area.cpp");
    await t.show("main.cpp", s.errors("main.cpp"));
});
