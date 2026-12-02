import { test } from "@clice/tools/testing";

// A use no call spells, and a call a #define body writes, are named in a
// message and left as they are: the pointer's type and the macro are the
// user's to change.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", { replace: "int area(int width, int height)", with: "int area(int height, int width)" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "int |area(int height"), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
