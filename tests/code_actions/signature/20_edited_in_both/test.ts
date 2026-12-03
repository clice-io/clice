import { test } from "@clice/tools/testing";

// The user added the parameter to both declarations by hand: where the
// definition's goes, beside their own, is theirs, which keeps the change
// from being made.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "int area(int width);",
        with: "int area(int width, int height = 1);",
    });
    s.edit("main.cpp", {
        replace: "int area(int width) {",
        with: "int area(int width, int height) {",
    });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "int |area(int width, int height = 1)"), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
