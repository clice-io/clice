import { answers } from "@clice/tools/testing";

// In main.cpp a body moves after no definition of the class's: `draw`
// comes before an include the body may need, `extra` is compiled under a
// conditional alone. It goes at the end of the file. clice inspect has no
// host to send any body to.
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
