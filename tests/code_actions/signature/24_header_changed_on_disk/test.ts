import { test } from "@clice/tools/testing";

// macros.h, which area.cpp includes, changed on disk to define the
// parameter's new name, and the index of area.cpp is held: what the name
// means there is unknown until the index catches up, which keeps the change
// from being made.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("area.h");
    await s.indexed();
    const held = await s.park("compileUnit", "area.cpp", { at: "worker" });
    t.disk.edit("macros.h", { after: "#define LIMIT 10\n", insert: "#define side 0\n" });
    await s.poll("workspace");
    await held.reached();
    s.edit("area.h", { replace: "int width,", with: "int side," });
    await s.diagnostics("area.h");
    await t.show(
        "actions",
        s.codeActions(t.at("area.h", "int |area("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
    await held.release();
});
