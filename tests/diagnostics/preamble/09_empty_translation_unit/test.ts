import { expect } from "vitest";
import { test } from "@clice/tools/testing";

// A C preamble holding only leading directives (such as `#if 0`, `#define`,
// or an empty/skipped `#include`) has no declarations of its own and must not
// leak `-Wempty-translation-unit` from its PCH build, including under
// `-Werror` or a diagnostic pragma; a genuinely empty C file without leading
// directives still warns.
test(async (t) => {
    const s = await t.start();
    for (const file of [
        "if_dead.c",
        "if_else.c",
        "if_include.c",
        "pragma_pedantic.c",
        "werror.c",
        "empty.c",
    ]) {
        await t.show(file, s.diagnostics(file));
    }
    expect((await s.counts()).pch).toBe(5);
});
