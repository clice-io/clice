import { test, type TestContext } from "@clice/tools/testing";

const ONLY = ["refactor.rewrite.changeSignature"];
const TITLE = "Apply the new signature of 'scale' everywhere";

/// The action after `file`'s declaration of `scale` was edited as `edit`
/// says, applied unless `refused`, and what the calls compile with then.
async function change(
    t: TestContext,
    file: string,
    edit: { replace: string; with: string },
    refused = false,
): Promise<void> {
    const s = await t.start();
    await s.diagnostics(file);
    await s.indexed();
    s.edit(file, edit);
    await s.diagnostics(file);
    const at = t.at(file, "int |scale(");
    await t.show("actions", s.codeActions(at, { only: ONLY }));
    if (refused) {
        return;
    }
    await t.show("applied", s.applyAction(at, TITLE));
    // The others compile against the saved file.
    s.save(file);
    await t.show("main.cpp", s.errors("main.cpp"));
}

// A new parameter before one a call passes takes its default there.
test("inserted", (t) =>
    change(t, "scale.h", {
        replace: "int value, int factor = 2",
        with: "int value, int offset = 0, int factor = 2",
    }));

// A default removed is passed where the calls left it out.
test("removed", (t) => change(t, "scale.h", { replace: "int factor = 2", with: "int factor" }));

// A default written on the definition goes to the declaration callers see.
test("from the definition", (t) =>
    change(t, "scale.cpp", { replace: "int factor)", with: "int factor, int offset = 0)" }));

// Without a default, the calls have no value to pass.
test("no value", (t) =>
    change(
        t,
        "scale.h",
        { replace: "int value, int factor = 2", with: "int value, int offset, int factor = 2" },
        true,
    ));

// A default that names something — a variable, a literal's operator — is not
// written at the calls, whose scope may see another.
test("named default", (t) =>
    change(
        t,
        "scale.h",
        {
            replace: "int value, int factor = 2",
            with: "int value, int offset = base, int factor = 2",
        },
        true,
    ));

test("literal operator", (t) =>
    change(
        t,
        "scale.h",
        {
            replace: "int value, int factor = 2",
            with: "int value, int offset = 1_steps, int factor = 2",
        },
        true,
    ));

test("character literal operator", (t) =>
    change(
        t,
        "scale.h",
        {
            replace: "int value, int factor = 2",
            with: "int value, int offset = L'a'_steps, int factor = 2",
        },
        true,
    ));

// A comment between the `=` and the default is the declaration's own.
test("commented default", (t) =>
    change(t, "scale.h", {
        replace: "int value, int factor = 2",
        with: "int value, int offset = /* none */ 0, int factor = 2",
    }));
