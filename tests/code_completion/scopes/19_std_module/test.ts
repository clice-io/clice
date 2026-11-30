import { answers, test, type AnswersContext } from "@clice/tools/testing";

async function items(a: AnswersContext): Promise<void> {
    for (const m of a.markers()) {
        await a.show(m.name, a.completion(m), { parts: ["insert", "edits"] });
    }
}

answers(
    "indexed",
    {
        paths: { server: "what the file does not import yet comes from the server's index" },
        indexing: true,
    },
    items,
);

// Until the index reads the std module, the standard library's table says
// what it exports: a rule keeps std.cppm out of the background index, and no
// file importing `std` builds it.
test("std module not indexed", async (t) => {
    const s = await t.start({
        config: { rules: [{ patterns: ["std.cppm"], background_index: false }] },
    });
    await s.indexed();
    await s.diagnostics("app.cppm");
    await t.show("module_unit", s.completion(t.marker("module_unit")), {
        parts: ["insert", "edits"],
    });
});
