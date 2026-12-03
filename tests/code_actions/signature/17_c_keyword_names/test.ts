import { test } from "@clice/tools/testing";

// The parameters swap in the definition, `new` keeping its name there.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("list.h");
    await s.indexed();
    s.edit("list.h", {
        replace: "struct node* new, struct node* head",
        with: "struct node* head, struct node* new",
    });
    await s.diagnostics("list.h");
    await t.show(
        "actions",
        s.codeActions(t.at("list.h", "void |insert("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
