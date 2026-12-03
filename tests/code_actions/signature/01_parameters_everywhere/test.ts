import { test } from "@clice/tools/testing";

const ONLY = ["refactor.rewrite.changeSignature"];

// The header is edited and left unsaved, as the index read it before: the
// action measures the parameters written against the index's.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("area.h");
    await s.indexed();
    const at = () => t.at("area.h", "int |area(");
    await t.show("unchanged", s.codeActions(at(), { only: ONLY }));
    s.edit("area.h", {
        replace: "int width, int height",
        with: "int height, int width, int depth = 1",
    });
    await s.diagnostics("area.h");
    await t.show("changed", s.codeActions(at(), { only: ONLY }));
    await t.show("applied", s.applyAction(at(), "Apply the new signature of 'area' everywhere"));
    // The others compile against the saved file.
    s.save("area.h");
    await t.show("area.cpp", s.errors("area.cpp"));
    await t.show("main.cpp", s.errors("main.cpp"));
});
