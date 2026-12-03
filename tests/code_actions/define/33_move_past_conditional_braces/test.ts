import { answers } from "@clice/tools/testing";

// Braces a conditional holds leave main.cpp's namespace blocks unread:
// whether `draw` is defined in a block of `ui` is not known, and the body
// goes at the end of the file, fully qualified. clice inspect has no host to
// send any body to.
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
