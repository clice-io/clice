import type * as proto from "vscode-languageserver-protocol";
import { test, type TestContext } from "@clice/tools/testing";

/// The server with `main.cpp` indexed, then its declaration of `area`
/// edited in the buffer.
async function edited(t: TestContext) {
    const s = await t.start();
    await s.diagnostics("main.cpp");
    await s.indexed();
    s.edit("main.cpp", {
        replace: "int area(int width, int height)",
        with: "int area(int height, int width)",
    });
    await s.diagnostics("main.cpp");
    return s;
}

// A use no call spells, and a call a #define body writes, are named in a
// message and left as they are: the pointer's type and the macro are the
// user's to change.
test("offered", async (t) => {
    const s = await edited(t);
    await t.show(
        "actions",
        s.codeActions(t.at("main.cpp", "int |area(int height"), {
            only: ["refactor.rewrite.changeSignature"],
        }),
    );
});

// The editor runs the action's command once it applied the edits, and the
// server shows the message.
test("told", async (t) => {
    const s = await edited(t);
    const { position } = s.position(t.at("main.cpp", "int |area(int height"));
    const [action] = await s.request<proto.CodeAction[]>("textDocument/codeAction", "main.cpp", {
        range: { start: position, end: position },
        context: { diagnostics: [], only: ["refactor.rewrite.changeSignature"] },
    });
    const command = action?.command;
    if (command === undefined) {
        throw new Error("the action carries no command");
    }
    await s.client.sendRequest("workspace/executeCommand", {
        command: command.command,
        arguments: command.arguments,
    });
    await t.show("guidance", await s.guidance());
});
