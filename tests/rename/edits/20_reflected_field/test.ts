import { answers } from "@clice/tools/testing";

answers({ paths: { server: "clice inspect does not rename" }, indexing: true }, async (a) => {
    await a.show("selection", {
        field: a.definition(a.marker("splice")),
        operand: a.definition(a.marker("operand")),
        references: a.references(a.marker("field")),
    });
    await a.show("rename", a.rename(a.marker("field"), "order_id", { compile: true }));
});
