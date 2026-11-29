import { answers } from "@clice/tools/testing";

// The project builds the standard library's module, as libc++'s std.cppm
// does: its headers' names, exported.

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
