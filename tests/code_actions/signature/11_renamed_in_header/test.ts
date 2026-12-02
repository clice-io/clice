import { test, type TestContext } from "@clice/tools/testing";

/// The action once the header renamed `width` to `name`.
async function renamed(t: TestContext, name: string) {
    const s = await t.start();
    await s.diagnostics("area.h");
    await s.indexed();
    s.edit("area.h", { replace: "int width,", with: `int ${name},` });
    await s.diagnostics("area.h");
    await t.show(
        "actions",
        s.codeActions(t.at("area.h", "int |area("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
}

// The definition's parameter, named as the header's was, follows, and so
// do its body's uses.
test("followed", (t) => renamed(t, "side"));

// The body names `doubled` already: the parameter would hide it.
test("taken", (t) => renamed(t, "doubled"));
