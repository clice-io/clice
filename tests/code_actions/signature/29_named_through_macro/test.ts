import { test } from "@clice/tools/testing";

// The body names the global `extra` through EXTRA: a parameter of that name
// would take its place.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("area.h");
    await s.indexed();
    s.edit("area.h", { replace: "int height)", with: "int height, int extra = 0)" });
    await s.diagnostics("area.h");
    await t.show(
        "actions",
        s.codeActions(t.at("area.h", "int |area("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
