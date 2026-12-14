import { expect } from "vitest";
import { test, type Serve } from "@clice/tools/testing";

async function builds(
    s: Serve,
    file: string,
): Promise<{ compile: number | undefined; pch: number | undefined }> {
    await s.sync();
    const counts = (await s.counts()).files[file];
    return { compile: counts?.compile, pch: counts?.pch };
}

// A non-self-contained header with a guarded circular include (past the
// preamble, or checked via __has_include in the preamble) must keep its
// compile, PCH, and self-containment decision across later requests on the
// unchanged or edited buffer.
test("cyclic include reuses host compile", async (t) => {
    const s = await t.start();
    expect(await s.errors("main.cpp")).toEqual([]);
    await t.show("header.h", s.diagnostics("header.h"));
    const first = await builds(s, "header.h");
    expect(first.compile).toBe(2);

    await t.show("hover", s.hover(t.marker("read")));
    expect(await s.errors("header.h")).toEqual([]);
    await s.semanticTokens("header.h");
    await s.documentSymbols("header.h");
    expect(await builds(s, "header.h")).toEqual(first);

    // An unsaved edit reuses the self-containment decision and compiles once.
    s.edit("header.h", {
        replace: "ctx.value + cycle_offset()",
        with: "ctx.value + cycle_offset() + 1",
    });
    expect(await s.errors("header.h")).toEqual([]);
    const edited = await builds(s, "header.h");
    expect(edited.compile).toBe((first.compile ?? 0) + 1);

    await s.semanticTokens("header.h");
    expect(await s.errors("header.h")).toEqual([]);
    expect(await builds(s, "header.h")).toEqual(edited);
});

test("preamble __has_include of focus file reuses pch", async (t) => {
    const s = await t.start();
    expect(await s.errors("main.cpp")).toEqual([]);
    await t.show("checked_header.h", s.diagnostics("checked_header.h"));
    const first = await builds(s, "checked_header.h");
    expect(first.compile).toBe(2);

    await t.show("hover", s.hover(t.marker("checked")));
    expect(await s.errors("checked_header.h")).toEqual([]);
    await s.semanticTokens("checked_header.h");
    expect(await builds(s, "checked_header.h")).toEqual(first);
});
