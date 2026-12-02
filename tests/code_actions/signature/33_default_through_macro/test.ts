import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", { replace: "int value EQ 1)", with: "int value EQ 1, int by = 2)" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "int |scale("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
