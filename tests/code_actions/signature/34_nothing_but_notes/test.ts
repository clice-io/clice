import { test } from "@clice/tools/testing";

// Retyped, the function has no other declaration and no call to change:
// the action edits nothing, and says the pointer is left as it is.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", { replace: "void report(int code)", with: "void report(long code)" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "void |report("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
