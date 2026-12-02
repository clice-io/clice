import { test, type TestContext } from "@clice/tools/testing";

/// The action once `shapes.h`'s declaration was edited as `edit` says.
async function removed(t: TestContext, edit: { replace: string; with: string }, at: string) {
    const s = await t.start();
    await s.diagnostics("shapes.h");
    await s.indexed();
    s.edit("shapes.h", edit);
    await s.diagnostics("shapes.h");
    await t.show(
        "actions",
        s.codeActions(t.at("shapes.h", at), { only: ["refactor.rewrite.changeSignature"] }),
    );
}

// The definition's body still uses `height`: removing it is the user's
// to do there first.
test("used", (t) =>
    removed(
        t,
        { replace: "int area(int width, int height)", with: "int area(int width)" },
        "int |area(",
    ));

// `factor` is used nowhere: it goes from the definition and the calls.
test("unused", (t) =>
    removed(
        t,
        { replace: "int scaled(int value, int factor)", with: "int scaled(int value)" },
        "int |scaled(",
    ));

// The body uses `limit` through a macro's expansion.
test("through a macro", (t) =>
    removed(
        t,
        { replace: "int capped(int value, int limit)", with: "int capped(int value)" },
        "int |capped(",
    ));
