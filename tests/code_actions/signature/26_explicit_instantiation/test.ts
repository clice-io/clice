import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "T scale(T value, int factor)",
        with: "T scale(T value, int factor, int bias = 0)",
    });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "T |scale(T value"), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
