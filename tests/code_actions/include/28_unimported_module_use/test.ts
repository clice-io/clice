import { answers } from "@clice/tools/testing";

// Unimported transitive module (`err_module_unimported_use`) offers importing
// the defining module, unexported GMF headers (`err_module_unimported_use_header`)
// offer the public header (following IWYU private pragmas), and already-imported
// modules never duplicate their own import.

answers(
    {
        paths: {
            server: "the modules and headers come from the project index, which clice inspect does not build",
        },
        indexing: true,
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(m.name, a.codeActions(m, { only: ["quickfix"], compile: true }));
        }
    },
);
