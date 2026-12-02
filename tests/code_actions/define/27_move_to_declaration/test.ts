import { answers, test } from "@clice/tools/testing";

answers("answers", async (a) => {
    for (const m of a.markers()) {
        await a.show(
            m.name,
            a.codeActions(m, { only: ["refactor.rewrite.define"], compile: true }),
        );
    }
});

// The server compiles main.cpp with widget.h as saved: this moves a body
// into the header, saves both and reads main.cpp's errors.
test("moved body compiles", async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await t.show(
        "main.cpp",
        s.applyAction(
            t.marker("resize"),
            "Move the body of 'ns::Widget::resize' to its declaration",
        ),
    );
    s.save("widget.h");
    s.save("main.cpp");
    await t.show("errors", s.errors("main.cpp"));
});
