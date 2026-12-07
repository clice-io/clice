import { test, type TestContext } from "@clice/tools/testing";
import type * as proto from "vscode-languageserver-protocol";

/// The actions once a parameter without a default was added, which the
/// call has no value for, asked by a client announcing `capabilities`.
async function refused(t: TestContext, capabilities: proto.ClientCapabilities) {
    const s = await t.start({ capabilities });
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", { replace: "int scale(int value)", with: "int scale(int value, int by)" });
    await s.diagnostics("main.cpp");
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "int |scale("), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
}

// A client that shows disabled actions, and takes plain changes.
test("disabled", (t) => refused(t, { textDocument: { codeAction: { disabledSupport: true } } }));

// One that does not show them gets none.
test("left out", (t) => refused(t, {}));
