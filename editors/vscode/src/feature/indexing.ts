import * as vscode from "vscode";
import { State } from "vscode-languageclient/node";
import { registerCommand } from "../commands";
import type { ClientHandle } from "../client";
import type {
    IndexingAction,
    IndexingResult,
    IndexingStateParams,
} from "@clice/tools/protocol" with { "resolution-mode": "import" };

/** Background indexing control: two commands (`Toggle Background Indexing` and
 * `Reindex Workspace`) plus a lightweight status bar indicator shown only
 * while background indexing is paused, staying in sync with CLI pause/resume
 * and leases via `clice/indexingState`. */
export function registerBackgroundIndexing(
    client: ClientHandle,
    ext: vscode.ExtensionContext,
): vscode.StatusBarItem {
    const statusBar = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 50);
    statusBar.text = "$(debug-pause) clice: Indexing Paused";
    statusBar.command = "clice.toggleIndexing";

    function apply(state: IndexingStateParams) {
        if (!client.isRunning() || !state.paused) {
            statusBar.hide();
            return;
        }
        if (state.leases > 0 && state.manual) {
            statusBar.tooltip =
                "Background indexing is paused manually and by a CLI lease (click to clear manual pause)";
        } else if (state.leases > 0) {
            statusBar.tooltip =
                "Background indexing is paused by a CLI lease (click to also pause manually)";
        } else {
            statusBar.tooltip = "Background indexing is paused (click to resume)";
        }
        statusBar.show();
    }

    async function send(action: IndexingAction): Promise<IndexingResult | undefined> {
        try {
            return await client.sendRequest<IndexingResult>("clice/indexing", { action });
        } catch {
            return undefined;
        }
    }

    /// Bumped on every status refresh or notification so a stale status reply
    /// cannot overwrite a newer state.
    let generation = 0;

    async function refresh() {
        generation += 1;
        const current = generation;
        if (!client.isRunning()) {
            statusBar.hide();
            return;
        }
        const result = await send("status");
        if (current !== generation || !result) {
            return;
        }
        apply(result);
    }

    async function toggle() {
        generation += 1;
        const result = await send("toggle");
        if (!result) {
            void vscode.window.showWarningMessage("clice: server not ready");
            return;
        }
        apply(result);
        if (!result.manual && result.leases > 0) {
            void vscode.window.showInformationMessage(
                "clice: manual pause cleared; indexing will resume once the active CLI lease ends.",
            );
        }
    }

    async function reindex() {
        generation += 1;
        const result = await send("reindex");
        if (!result) {
            void vscode.window.showWarningMessage("clice: server not ready");
            return;
        }
        apply(result);
        if (result.leases > 0) {
            void vscode.window.showWarningMessage(
                "clice: cannot reindex while a CLI pause lease is active.",
            );
        }
    }

    client.onNotification("clice/indexingState", (state: IndexingStateParams) => {
        generation += 1;
        apply(state);
    });

    ext.subscriptions.push(
        statusBar,
        registerCommand("clice.toggleIndexing", toggle),
        registerCommand("clice.reindex", reindex),
        client.onDidChangeState((event) => {
            if (event.newState === State.Starting) {
                return;
            }
            void refresh();
        }),
    );

    return statusBar;
}
