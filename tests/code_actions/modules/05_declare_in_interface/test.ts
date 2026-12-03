import { answers, test } from "@clice/tools/testing";

answers(
    "answers",
    {
        paths: {
            server: "the other units of a module come from the project, which clice inspect does not read",
        },
        indexing: true,
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(
                m.name,
                a.codeActions(m, {
                    only: ["refactor.rewrite.define", "refactor.rewrite.declare"],
                    compile: true,
                }),
            );
        }
    },
);

// The answers test checks foo.cpp against the interface as saved: this
// declares a function, saves both and reads what foo.cpp compiles to.
test("declaration compiles", async (t) => {
    const s = await t.start();
    await s.diagnostics("foo.cppm");
    await s.diagnostics("foo.cpp");
    await s.indexed();
    await t.show("applied", s.applyAction(t.marker("fresh"), "Declare 'foo::fresh' in foo.cppm"));
    s.save("foo.cppm");
    s.save("foo.cpp");
    await t.show("foo.cppm", s.errors("foo.cppm"));
    await t.show("foo.cpp", s.errors("foo.cpp"));
});
