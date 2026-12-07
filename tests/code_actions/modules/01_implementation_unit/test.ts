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

// The answers test checks foo.cppm; foo.cpp imports the interface as the
// server has it saved: this moves a body, saves both and reads foo.cpp's
// errors.
test("moved body compiles", async (t) => {
    const s = await t.start();
    await s.diagnostics("foo.cppm");
    await s.diagnostics("foo.cpp");
    await s.indexed();
    await t.show(
        "foo.cppm",
        s.applyAction(t.marker("deduced"), "Move the body of 'foo::deduced' to foo.cpp"),
    );
    s.save("foo.cppm");
    s.save("foo.cpp");
    await t.show("foo.cpp", s.errors("foo.cpp"));
});
