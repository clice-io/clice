import { answers } from "@clice/tools/testing";

answers(async (a) => {
    await a.show(
        "all",
        a.codeActions(a.marker("typo"), { only: ["source.fixAll"], compile: true }),
    );
});
