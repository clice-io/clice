import { test } from "@clice/tools/testing";

// Renamed in the definition, the parameter is renamed in the header's
// trailing return type too.
test("renamed", async (t) => {
    const s = await t.start();
    await s.diagnostics("area.cpp");
    await s.indexed();
    s.edit("area.cpp", { replace: "auto area(int width,", with: "auto area(int side," });
    await s.diagnostics("area.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("area.cpp", "auto |area("), {
            only: ["refactor.rewrite.changeSignature"],
            compile: true,
        }),
    );
});

// The header's trailing return type uses `depth`, which the definition no
// longer takes.
test("removed", async (t) => {
    const s = await t.start();
    await s.diagnostics("area.cpp");
    await s.indexed();
    s.edit("area.cpp", {
        replace: "int volume(int side, int depth)",
        with: "int volume(int side)",
    });
    await s.diagnostics("area.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("area.cpp", "int |volume("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
