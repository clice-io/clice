import { test } from "@clice/tools/testing";

// The user renamed the parameter in the definition and its last use by
// hand, to a name going on from the old one, and changed a line further
// down: the use on a line they left as it was follows, the one on a line
// they changed is theirs, and the message says so.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "int area(int width, int height) {",
        with: "int area(int widths, int height) {",
    });
    s.edit("main.cpp", { replace: "doubled * width * height", with: "doubled * widths * height" });
    s.edit("main.cpp", { replace: "area(1, 2)", with: "area(3, 4)" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "int |area(int widths"), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
