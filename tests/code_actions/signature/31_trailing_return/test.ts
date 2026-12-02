import { test } from "@clice/tools/testing";

// Renamed in the definition, the parameter is renamed in the header's
// trailing return type too.
test(async (t) => {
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
