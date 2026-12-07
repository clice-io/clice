import { answers } from "@clice/tools/testing";

answers(async (a) => {
    const endif = a.marker("endif");
    await a.show("source", a.codeActions(endif, { only: ["source"] }));
    await a.show("every kind", a.codeActions(endif));
});
