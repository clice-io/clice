import { answers } from "@clice/tools/testing";

answers(async (a) => {
    const alias = a.marker("alias");
    await a.show("each", a.codeActions(alias, { only: ["quickfix"] }));
    await a.show("all", a.codeActions(alias, { only: ["source.fixAll"], compile: true }));
});
