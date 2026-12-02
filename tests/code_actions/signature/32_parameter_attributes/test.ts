import { test } from "@clice/tools/testing";

// The definition's parameter, retyped, carries an attribute whose list
// holds a comma: the header takes the new type, and keeps its default.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("shapes.cpp");
    await s.indexed();
    s.edit("shapes.cpp", { replace: "int area(int width", with: "int area(long width" });
    await s.diagnostics("shapes.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("shapes.cpp", "int |area("), {
            only: ["refactor.rewrite.changeSignature"],
            compile: true,
        }),
    );
});
