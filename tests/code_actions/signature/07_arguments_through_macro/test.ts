import { test } from "@clice/tools/testing";

// SIZE expands to two arguments the call does not write apart: the call
// cannot be rewritten, which keeps the change from being made. TWICE's
// commas stand in parentheses, and it passes one argument.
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
        "actions",
        s.codeActions(t.at("main.cpp", "int |area(int height"), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
