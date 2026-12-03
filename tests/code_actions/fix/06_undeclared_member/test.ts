import { answers, test } from "@clice/tools/testing";

answers("answers", async (a) => {
    for (const m of a.markers()) {
        await a.show(m.name, a.codeActions(m, { only: ["quickfix"], compile: true }));
    }
});

// The answers test checks main.cpp, which reads widget.h as the server has
// it saved: this saves both and reads what each compiles to.
test("declared member compiles", async (t) => {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await t.show(
        "main.cpp",
        s.applyAction(t.marker("say_hello"), "Declare public 'say_hello' in 'Widget'"),
    );
    s.save("widget.h");
    s.save("main.cpp");
    await t.show("errors", s.errors("main.cpp"));
});
