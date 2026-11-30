import { answers } from "@clice/tools/testing";

answers(
    {
        paths: {
            server: "the headers come from the project index, which clice inspect does not build",
        },
        indexing: true,
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(m.name, a.codeActions(m, { only: ["quickfix"], compile: true }));
        }
    },
);
