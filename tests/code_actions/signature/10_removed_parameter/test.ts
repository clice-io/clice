import { test, type TestContext } from "@clice/tools/testing";

/// The action once `file`'s declaration of the function `at` names was
/// edited as `edit` says.
async function removed(
    t: TestContext,
    file: string,
    edit: { replace: string; with: string },
    at: string,
) {
    const s = await t.start();
    await s.diagnostics(file);
    await s.indexed();
    s.edit(file, edit);
    await s.diagnostics(file);
    await t.show(
        "actions",
        s.codeActions(t.at(file, at), { only: ["refactor.rewrite.changeSignature"] }),
    );
}

// The definition's body still uses `height`: removing it is the user's
// to do there first.
test("used", (t) =>
    removed(
        t,
        "shapes.h",
        { replace: "int area(int width, int height)", with: "int area(int width)" },
        "int |area(",
    ));

// `factor` is used nowhere: it goes from the definition and the calls.
test("unused", (t) =>
    removed(
        t,
        "shapes.h",
        { replace: "int scaled(int value, int factor)", with: "int scaled(int value)" },
        "int |scaled(",
    ));

// The body uses `limit` through a macro's expansion.
test("through a macro", (t) =>
    removed(
        t,
        "shapes.h",
        { replace: "int capped(int value, int limit)", with: "int capped(int value)" },
        "int |capped(",
    ));

// Removed from the definition itself, whose body still uses it.
test("used by the edited definition", (t) =>
    removed(
        t,
        "shapes.cpp",
        { replace: "int area(int width, int height)", with: "int area(int width)" },
        "int |area(",
    ));

// The user took the use out of the body as they removed the parameter.
test("taken out of the body", (t) =>
    removed(
        t,
        "shapes.cpp",
        {
            replace: "int area(int width, int height) { return width * height; }",
            with: "int area(int width) { return width * 2; }",
        },
        "int |area(",
    ));
