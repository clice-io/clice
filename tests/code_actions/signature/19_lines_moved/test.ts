import { test } from "@clice/tools/testing";

// The parameter list now spans two lines: what the notice names below it
// is on the line the buffer has it.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "int area(int width, int height)",
        with: "int area(int height,\n         int width)",
    });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "int |area("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
