import { test } from "@clice/tools/testing";

// The definition now takes nothing, written `(void)`: so does the header's
// declaration.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("count.c");
    await s.indexed();
    s.edit("count.c", { replace: "int count(int unused)", with: "int count(void)" });
    await s.diagnostics("count.c");
    await t.show(
        "actions",
        s.codeActions(t.at("count.c", "int |count("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
