import { test } from "@clice/tools/testing";

// The parameters of `area` swapped in its definition, unsaved, as the index
// read the file before: what the action makes of the calls.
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
