import { test } from "@clice/tools/testing";

test("retarget", async (t) => {
    const s = await t.start();
    const file = "main.cpp";
    await t.show("initial", s.diagnostics(file));
    await t.show("before", {
        tokens: s.semanticTokens(file),
        outline: s.documentSymbols(file),
        references: s.references(t.marker("target")),
        selector: s.references(t.marker("selector")),
        type: s.hover(t.at(file, "auto |number")),
    });

    s.edit(file, { replace: "^^Row::count", with: "^^Row::missing" });
    await t.show("broken", s.diagnostics(file));
    await t.show("unaffected", s.semanticTokens(t.at(file, "long |price")));

    s.edit(file, { replace: "^^Row::missing", with: "^^Row::price" });
    const target = t.at(file, "^^Row::|price");
    await t.show("recovered", {
        diagnostics: s.diagnostics(file),
        token: s.semanticTokens(target),
        definition: s.definition(target),
        references: s.references(target),
        previous: s.references(t.at(file, "int |count")),
        type: s.hover(t.at(file, "auto |number")),
        outline: s.documentSymbols(file),
    });
});
