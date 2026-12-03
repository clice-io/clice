import { answers } from "@clice/tools/testing";

// The include the fixes add is found in the pixi environment's include
// directory alone, which -nostdinc leaves in: no compile check.
answers(async (a) => {
    await a.show("first", a.codeActions(a.marker("first"), { only: ["source.fixAll"] }));
});
