import { test, type TestContext } from "@clice/tools/testing";

/// The action once item.cpp's definition of `name` takes `int to = 0`.
async function added(t: TestContext, name: string, compiled: boolean) {
    const s = await t.start();
    await s.diagnostics("item.cpp");
    await s.indexed();
    s.edit("item.cpp", {
        replace: `void ${name}(Item& item) {`,
        with: `void ${name}(Item& item, int to = 0) {`,
    });
    await s.diagnostics("item.cpp");
    const at = t.at("item.cpp", `void |${name}(`);
    await t.show("actions", s.codeActions(at, { only: ["refactor.rewrite.changeSignature"] }));
    if (!compiled) {
        return;
    }
    await t.show("applied", s.applyAction(at, `Apply the new signature of '${name}' everywhere`));
    s.save("item.cpp");
    await t.show("main.cpp", s.errors("main.cpp"));
}

// The friend declaration comes first in the header, but a friend
// declaration takes default arguments only as the function's one
// declaration: the default goes on the other.
test("declared beside", (t) => added(t, "reset", true));

// The header declares `clear` only as a friend: the call in main.cpp would
// not see the default, which keeps the change from being made.
test("only a friend", (t) => added(t, "clear", false));
