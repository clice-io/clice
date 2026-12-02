import { test, type TestContext } from "@clice/tools/testing";

/// The action once the last declaration of `name` takes `int times = 1`,
/// placed after `before`.
async function added(t: TestContext, before: string, name: string) {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", { after: before, insert: ", int times = 1" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", `void |${name}(int by, int times`), {
            only: ["refactor.rewrite.changeSignature"],
            compile: true,
        }),
    );
}

// The default goes to the first declaration, which the call before the
// last one sees.
test("declaration", (t) => added(t, "void move() { shift(1); }\nvoid shift(int by", "shift"));

// The first is the definition here, which then holds it.
test("definition", (t) => added(t, "void spin() { turn(1); }\nvoid turn(int by", "turn"));

// The definition writes the defaults, after the call: the call would not
// see the new one, which keeps the change from being made.
test("defaults after the call", async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", { after: "void slide(int by, int scale = 1", insert: ", int times = 1" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "void |slide(int by, int scale = 1"), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
