import { test, type TestContext } from "@clice/tools/testing";

/// The action once the parameters swapped and the user changed the call
/// `ratio(1, 2)` to `call` by hand: what it passes now is theirs, which
/// keeps the change from being made.
async function edited(t: TestContext, call: string) {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "double ratio(double top, double bottom)",
        with: "double ratio(double bottom, double top)",
    });
    s.edit("main.cpp", { replace: "ratio(1, 2)", with: call });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "double |ratio("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
}

// The number goes on past what the index read.
test("number", (t) => edited(t, "ratio(1.5, 2)"));

// A sign stands before it.
test("negated", (t) => edited(t, "ratio(-1, 2)"));
