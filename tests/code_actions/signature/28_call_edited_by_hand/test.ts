import { test } from "@clice/tools/testing";

// The user changed the call's first argument by hand, `1` to `1.5`: what
// it passes now is theirs, which keeps the change from being made.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "double ratio(double top, double bottom)",
        with: "double ratio(double bottom, double top)",
    });
    s.edit("main.cpp", { replace: "ratio(1, 2)", with: "ratio(1.5, 2)" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "double |ratio("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
