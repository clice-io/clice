import { test } from "@clice/tools/testing";

// The base's default changes; the override, whose default is its own, keeps
// it, and both take the new parameter.
test(async (t) => {
    const s = await t.start();
    await s.diagnostics("shape.h");
    await s.indexed();
    s.edit("shape.h", {
        replace: "virtual double area(double scale = 1) const = 0",
        with: "virtual double area(double scale = 3, int precision = 0) const = 0",
    });
    await s.diagnostics("shape.h");
    await t.show(
        "actions",
        s.codeActions(t.at("shape.h", "virtual double |area("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});
