import { answers } from "@clice/tools/testing";

// Unqualified C names (`uint64_t`) under `import std;` trigger clang's
// `err_module_unimported_use_header` pointing at glibc's private
// `<bits/stdint-uintn.h>` with no FixIt. Quick fixes offer qualifying with
// `std::`, importing `std.compat`, and including portable `<cstdint>`; macros
// (`INT64_MAX`) offer only `<cstdint>`, and already-imported `std`/`std.compat`
// never duplicates `import std;` or suggests redundant headers.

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
