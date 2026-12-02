import { test } from "@clice/tools/testing";

// The friend declaration comes first in the header, but a friend
// declaration takes default arguments only as the function's one
// declaration: the default stays on the other.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("item.cpp");
    await s.indexed();
    s.edit("item.cpp", {
        replace: "void reset(Item& item) {",
        with: "void reset(Item& item, int to = 0) {",
    });
    await s.diagnostics("item.cpp");
    const at = t.at("item.cpp", "void |reset(");
    await t.show("actions", s.codeActions(at, { only: ["refactor.rewrite.changeSignature"] }));
    await t.show("applied", s.applyAction(at, "Apply the new signature of 'reset' everywhere"));
    s.save("item.cpp");
    await t.show("main.cpp", s.errors("main.cpp"));
});
