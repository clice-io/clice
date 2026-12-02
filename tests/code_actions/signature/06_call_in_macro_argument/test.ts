import { test } from "@clice/tools/testing";

// A call written in a macro's argument is spelled in the file: its
// parentheses hold its commas, and every expansion reads the same text.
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
            compile: true,
        }),
    );
});
