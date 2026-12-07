import { answers } from "@clice/tools/testing";

// clice inspect reads main.cpp alone: it removes the declaration there and
// knows nothing of the other files. The server's index places the header's
// declaration and lib.cpp's definition, and the use of parse_value in
// main.cpp's own definition of main keeps it.
answers(
    {
        indexing: true,
        paths: { separate: "the other files' declarations come from the index alone" },
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(
                m.name,
                a.codeActions(m, { only: ["refactor.rewrite.removeFunction"], compile: true }),
            );
        }
    },
);
