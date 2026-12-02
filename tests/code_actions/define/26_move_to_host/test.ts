import { answers, test } from "@clice/tools/testing";

// clice inspect compiles widget.h alone, with no index and no host: it shows
// the definitions it would send to the host source. The server places them
// in main.cpp, in its block of the namespace.
answers(
    "answers",
    {
        indexing: true,
        paths: { separate: "the host source and the index exist on the server alone" },
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(
                m.name,
                a.codeActions(m, { only: ["refactor.rewrite.define"], compile: true }),
            );
        }
    },
);

// The answers test checks widget.h alone; main.cpp reads it as the server
// has it saved: this applies a move, saves both and reads main.cpp's errors.
test("moved body compiles", async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.diagnostics("widget.h");
    await s.indexed();
    await t.show(
        "widget.h",
        s.applyAction(t.marker("twice"), "Move the body of 'ns::Widget::twice' to main.cpp"),
    );
    s.save("widget.h");
    s.save("main.cpp");
    await t.show("main.cpp", s.errors("main.cpp"));
});
