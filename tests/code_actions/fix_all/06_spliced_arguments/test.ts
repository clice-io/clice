import { answers } from "@clice/tools/testing";

answers(async (a) => {
    const dimensions = a.marker("dimensions");
    await a.show("each", a.codeActions(dimensions, { only: ["quickfix"], compile: true }));
    await a.show("all", a.codeActions(dimensions, { only: ["source.fixAll"], compile: true }));
});
