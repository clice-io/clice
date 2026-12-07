import { answers } from "@clice/tools/testing";

answers(async (a) => {
    for (const m of a.markers()) {
        await a.show(
            m.name,
            a.codeActions(m, {
                only: ["refactor.inline.macro", "refactor.inline.macroOneLevel"],
                compile: true,
            }),
        );
    }
});
