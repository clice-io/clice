import { answers } from "@clice/tools/testing";

// clice inspect compiles color.h alone, where nothing converts Color: it
// scopes the enum. The server's index finds it used in the sources, whose
// conversions it cannot see — color.cpp returns one as an int.
answers(
    {
        indexing: true,
        paths: { separate: "the uses in other files come from the index alone" },
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(
                m.name,
                a.codeActions(m, { only: ["refactor.rewrite.scopifyEnum"], compile: true }),
            );
        }
    },
);
