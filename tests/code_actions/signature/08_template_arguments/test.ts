import { test } from "@clice/tools/testing";

// A `<` opens template arguments after a template's name and compares after
// a variable's: the index tells which, and the commas the arguments stand
// between.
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
