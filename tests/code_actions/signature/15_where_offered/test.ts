import { test } from "@clice/tools/testing";

const ONLY = ["refactor.rewrite.changeSignature"];

// Offered in the parameter list, where the user typed, and not in the body.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "int area(int width, int height)",
        with: "int area(int height, int width)",
    });
    await s.diagnostics("main.cpp");
    await t.show(
        "parameter",
        s.codeActions(t.at("main.cpp", "int |height, int width"), { only: ONLY }),
    );
    await t.show("body", s.codeActions(t.at("main.cpp", "int |result"), { only: ONLY }));
});
