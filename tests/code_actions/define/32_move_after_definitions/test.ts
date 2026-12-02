import { answers, test } from "@clice/tools/testing";

// In main.cpp a body moves after the class's last definition at namespace
// scope, `draw`, spelled for the namespace block holding it: not after
// `run`, in the body of the nested class, nor after `~Widget`, which ends
// in `= default`. Reopening `ui` declares no other namespace of the name
// `padded` qualifies with. A definition of `part` or `slot`, and those of
// the members `Widget` lacks, go past where main.cpp defines `Part` and
// `Slot`, which they return. clice inspect has no host to send any
// body to.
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

// main.cpp reads widget.h as the server has it saved: this applies the move
// of a body naming a class the namespace hides, saves both and reads
// main.cpp's errors.
test("moved body compiles", async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.diagnostics("widget.h");
    await s.indexed();
    await t.show(
        "widget.h",
        s.applyAction(t.marker("make"), "Move the body of 'ui::Widget::make' to main.cpp"),
    );
    s.save("widget.h");
    s.save("main.cpp");
    await t.show("errors", s.errors("main.cpp"));
});
