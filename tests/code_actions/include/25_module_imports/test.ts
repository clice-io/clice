import { answers } from "@clice/tools/testing";

answers(
    {
        paths: {
            server: "the modules come from the project's index and modules, which clice inspect does not read",
        },
        indexing: true,
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(m.name, a.codeActions(m, { only: ["quickfix"], compile: true }));
        }
    },
);
