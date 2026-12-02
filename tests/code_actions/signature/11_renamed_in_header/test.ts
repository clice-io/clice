import { test, type TestContext } from "@clice/tools/testing";

/// The action on `name` once the header reads `edited` for `original`.
async function changed(t: TestContext, name: string, original: string, edited: string) {
    const s = await t.start();
    await s.diagnostics("area.h");
    await s.indexed();
    s.edit("area.h", { replace: original, with: edited });
    await s.diagnostics("area.h");
    await t.show(
        "actions",
        s.codeActions(t.at("area.h", `int |${name}(`), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
}

// The definition's parameter, named as the header's was, follows, and so
// do its body's uses.
test("followed", (t) => changed(t, "area", "int width,", "int side,"));

// The body names `doubled` already: the parameter would hide it.
test("taken", (t) => changed(t, "area", "int width,", "int doubled,"));

// The definition names the header's `depth` `d`: renamed as the header's
// `side`, it would name two parameters `d`.
test("another parameter's", (t) => changed(t, "volume", "int side,", "int d,"));

// A function-try-block's handler is the body's too.
test("taken in a handler", (t) => changed(t, "volume", "int side,", "int fallback,"));

// The new parameter is named as the definition names another.
test("added", (t) => changed(t, "volume", "int depth)", "int depth, int d = 1)"));

// What the handler catches is named as the new parameter.
test("caught", (t) => changed(t, "volume", "int depth)", "int depth, int code = 0)"));
