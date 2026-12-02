import { test } from "@clice/tools/testing";

// Unnamed parameters are told apart by their types; the definition keeps
// its own names.
test("types", async (t) => {
    const s = await t.start();
    await s.diagnostics("put.h");
    await s.indexed();
    s.edit("put.h", { replace: "void put(int, double)", with: "void put(double, int)" });
    await s.diagnostics("put.h");
    const at = t.at("put.h", "void |put(");
    await t.show("actions", s.codeActions(at, { only: ["refactor.rewrite.changeSignature"] }));
    await t.show("applied", s.applyAction(at, "Apply the new signature of 'put' everywhere"));
    // The others compile against the saved file.
    s.save("put.h");
    await t.show("main.cpp", s.errors("main.cpp"));
});

// Two of one type are told apart by their names alone.
test("ambiguous", async (t) => {
    const s = await t.start();
    await s.diagnostics("put.h");
    await s.indexed();
    s.edit("put.h", { replace: "void put(int, double)", with: "void put(int, double, double)" });
    await s.diagnostics("put.h");
    await t.show(
        "actions",
        s.codeActions(t.at("put.h", "void |put("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});

// An unnamed parameter's type is all its list item writes: the attribute
// before it and the qualifier after it.
test("qualified", async (t) => {
    const s = await t.start();
    await s.diagnostics("put.h");
    await s.indexed();
    s.edit("put.h", {
        replace: "void mark([[maybe_unused]] int const, double)",
        with: "void mark(double, [[maybe_unused]] int const)",
    });
    await s.diagnostics("put.h");
    const at = t.at("put.h", "void |mark(");
    await t.show("actions", s.codeActions(at, { only: ["refactor.rewrite.changeSignature"] }));
    await t.show("applied", s.applyAction(at, "Apply the new signature of 'mark' everywhere"));
    s.save("put.h");
    await t.show("main.cpp", s.errors("main.cpp"));
});
