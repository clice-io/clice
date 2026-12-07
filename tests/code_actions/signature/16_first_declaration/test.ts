import { test } from "@clice/tools/testing";

// The default argument written on the last declaration goes to the first,
// which the call before the last sees.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        after: "void move() { shift(1); }\nvoid shift(int by",
        insert: ", int times = 1",
    });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "void |shift(int by, int times"), {
            only: ["refactor.rewrite.changeSignature"],
            compile: true,
        }),
    );
});
