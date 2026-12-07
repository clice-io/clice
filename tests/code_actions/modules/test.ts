import { answers } from "@clice/tools/testing";

// Which units a module has, and what each reads, come from the project's
// modules and index, which clice inspect does not read.
answers(
    {
        paths: {
            server: "the other units of a module come from the project, which clice inspect does not read",
        },
        indexing: true,
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(
                m.name,
                a.codeActions(m, {
                    only: ["refactor.rewrite.define", "refactor.rewrite.declare"],
                    compile: true,
                }),
            );
        }
    },
);
