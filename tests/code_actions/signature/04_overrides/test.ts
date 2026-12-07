import { test } from "@clice/tools/testing";

// The base's parameters change, and every override with it.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("shape.h");
    await s.indexed();
    s.edit("shape.h", {
        replace: "virtual double area(double scale) const = 0",
        with: "virtual double area(double scale, int precision = 2) const = 0",
    });
    await s.diagnostics("shape.h");
    const at = t.at("shape.h", "virtual double |area(");
    await t.show("actions", s.codeActions(at, { only: ["refactor.rewrite.changeSignature"] }));
    await t.show("applied", s.applyAction(at, "Apply the new signature of 'area' everywhere"));
    // The others compile against the saved file.
    s.save("shape.h");
    await t.show("main.cpp", s.errors("main.cpp"));
    await t.show("shape.cpp", s.errors("shape.cpp"));
});
