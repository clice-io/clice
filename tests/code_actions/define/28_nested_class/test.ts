import { answers } from "@clice/tools/testing";

// The server defines the class in main.cpp after the definitions of
// Widget's members there; clice inspect, with no host, shows the text alone.
answers(
    {
        indexing: true,
        paths: { separate: "the host source and the index exist on the server alone" },
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(
                m.name,
                a.codeActions(m, { only: ["refactor.rewrite.define"], compile: true }),
            );
        }
    },
);
