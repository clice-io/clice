import { expect } from "vitest";
import type * as proto from "vscode-languageserver-protocol";
import { test } from "@clice/tools/testing";

// A client that does not announce disabled actions gets none: the removal a
// use keeps disabled is left out.
test(async (t) => {
    const s = await t.start({ capabilities: {} });
    await s.diagnostics("main.cpp");
    const { position } = s.position(t.marker("used"));
    const actions = await s.request<proto.CodeAction[]>("textDocument/codeAction", "main.cpp", {
        range: { start: position, end: position },
        context: { diagnostics: [], only: ["refactor.rewrite.removeFunction"] },
    });
    expect(actions.length).toBe(0);
});
