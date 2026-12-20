import * as cp from "child_process";
import * as fs from "fs";
import * as net from "net";
import * as path from "path";
import * as vscode from "vscode";
import { window, ExtensionContext } from "vscode";
import {
    ClientCapabilities,
    LanguageClient,
    LanguageClientOptions,
    ServerOptions,
    State,
    StaticFeature,
    StreamInfo,
} from "vscode-languageclient/node";
import { ClientHandle } from "./client";
import { registerCommand } from "./commands";
import { LANGUAGES } from "./languages";
import { serverOutput, TraceChannel } from "./log";
import { exitsWithin, retire } from "./process";
import { enabled, getSetting, Setting, variable, workspaceDirectory } from "./setting";
import { registerAliasRedirect } from "./feature/aliases";
import { registerCompileCommand } from "./feature/command";
import { registerBuildConfiguration } from "./feature/configuration";
import { registerCompilationContext } from "./feature/context";
import { registerConflictCheck } from "./feature/conflicts";
import { registerCounterparts } from "./feature/counterparts";
import { registerIncludeCompletion } from "./feature/includes";
import { registerInactiveRegions } from "./feature/inactive";
import { registerBackgroundIndexing } from "./feature/indexing";
import { registerRefactorCommands } from "./feature/refactor";

let client: ClientHandle | undefined;

// Platform-specific builds of the extension ship the server under clice/;
// universal builds (a plain `vsce package` without the binary staged) carry
// none and require the clice.executable setting instead.
function bundledExecutable(context: ExtensionContext): string | undefined {
    const name = process.platform === "win32" ? "clice.exe" : "clice";
    const bundled = context.asAbsolutePath(path.join("clice", "bin", name));
    if (!fs.existsSync(bundled)) {
        return undefined;
    }
    if (process.platform !== "win32") {
        // VSIX extraction may drop the unix executable bit; restore it.
        try {
            fs.chmodSync(bundled, 0o755);
        } catch {
            // Best effort: if chmod fails, spawn will surface the error.
        }
    }
    return bundled;
}

/// Hang detection: a connect that neither succeeds nor fails, to a host that
/// drops it, is given up after 5 s.
function connectSocket(host: string, port: number): Promise<net.Socket> {
    return new Promise((resolve, reject) => {
        const socket = net.connect(port, host);
        const fail = (message: string) => {
            socket.destroy();
            reject(new Error(message));
        };
        socket.setTimeout(5000, () => {
            fail(`timed out connecting to clice at ${host}:${port}`);
        });
        socket.on("error", (error) => {
            fail(`cannot connect to clice at ${host}:${port}: ${error.message}`);
        });
        socket.on("connect", () => {
            socket.setTimeout(0);
            resolve(socket);
        });
    });
}

/// Connected by validateSettings and consumed by the server-options
/// factory. The server dedicates its LSP slot to the first accepted
/// connection and never reclaims it, so the reachability check must BE
/// the connection — a probe that disconnects would burn the slot.
let pendingSocket: net.Socket | undefined;

/// The previously spawned server, awaited before the next spawn. Lives
/// outside the factory because ClientHandle.renew() builds a fresh
/// client mid-session and the successor must still wait for this exit.
let child: cp.ChildProcess | undefined;

/// Resolves once the server spawned last has exited. The LSP exit already
/// told it to quit; the library tracks and kills only processes it spawned
/// itself.
async function retireChild(log: (line: string) => void): Promise<void> {
    if (!child) {
        return;
    }
    const previous = child;
    await window.withProgress(
        {
            location: vscode.ProgressLocation.Window,
            title: "clice: waiting for the previous server to exit",
        },
        () => retire(previous, { exit: 10_000, term: 5_000 }, log),
    );
}

/// Set by deactivate: the extension host is going away, and a server
/// started now would outlive it.
let deactivating = false;

/// Every start passes here, the client library's own restarts after a crash
/// included: none while clice.enable is off.
function refuseToStart(socket?: net.Socket): void {
    if (deactivating || !enabled()) {
        socket?.destroy();
        throw new Error(deactivating ? "clice is shutting down" : "clice is disabled");
    }
}

// Settings are read fresh on every (re)start so a plain server restart picks
// them up. Everything recoverable is validated in startServer before start()
// is ever called: a rejection here is terminal for the client instance and
// forces startServer to renew it.
function makeServerOptions(
    context: ExtensionContext,
    channel: vscode.OutputChannel,
): ServerOptions {
    return async (): Promise<StreamInfo | cp.ChildProcess> => {
        refuseToStart();
        const setting = getSetting();
        if (setting.mode === "socket") {
            const socket = pendingSocket;
            pendingSocket = undefined;
            if (socket && !socket.destroyed) {
                return { reader: socket, writer: socket };
            }
            // Library-initiated restart after a crash: no validation ran.
            const fresh = await connectSocket(setting.host, setting.port);
            refuseToStart(fresh);
            return { reader: fresh, writer: fresh };
        }
        const executable = setting.executable ?? bundledExecutable(context);
        if (!executable) {
            throw new Error("no clice executable available");
        }
        await retireChild((line) => {
            channel.appendLine(line);
        });
        refuseToStart();
        child = cp.spawn(executable, ["serve"], { cwd: workspaceDirectory(), env: setting.env });
        child.on("error", (error) => {
            channel.appendLine(`clice spawn failed: ${error.message}`);
        });
        return child;
    };
}

/// clice.executable may be a bare command name; spawn resolves those
/// against the PATH of the environment it starts the server in, so the
/// pre-start validation must look there too.
function findOnPath(command: string, env: NodeJS.ProcessEnv): string | undefined {
    const extensions =
        process.platform === "win32"
            ? (variable(env, "PATHEXT") ?? ".COM;.EXE;.BAT;.CMD").split(";")
            : [];
    for (const dir of (variable(env, "PATH") ?? "").split(path.delimiter)) {
        if (!dir) {
            continue;
        }
        for (const candidate of [command, ...extensions.map((ext) => command + ext)]) {
            const full = path.join(dir, candidate);
            try {
                fs.accessSync(full, fs.constants.X_OK);
                if (fs.statSync(full).isFile()) {
                    return full;
                }
            } catch {
                // Not here; keep searching.
            }
        }
    }
    return undefined;
}

async function validateSettings(context: ExtensionContext): Promise<string | undefined> {
    let setting: Setting;
    try {
        setting = getSetting();
    } catch (error) {
        return error instanceof Error ? error.message : String(error);
    }
    if (setting.mode === "socket") {
        pendingSocket?.destroy();
        pendingSocket = undefined;
        try {
            pendingSocket = await connectSocket(setting.host, setting.port);
            return undefined;
        } catch (error) {
            return error instanceof Error ? error.message : String(error);
        }
    }
    const executable = setting.executable ?? bundledExecutable(context);
    if (!executable) {
        return (
            "This build of the clice extension does not bundle the clice server; " +
            "set 'clice.executable' to a locally installed binary."
        );
    }
    if (executable.includes("/") || executable.includes("\\")) {
        try {
            if (!fs.statSync(executable).isFile()) {
                return `clice executable is not a file: ${executable}`;
            }
            fs.accessSync(executable, fs.constants.X_OK);
        } catch {
            return `clice executable not found or not executable: ${executable} — check 'clice.executable'.`;
        }
    } else if (!findOnPath(executable, setting.env)) {
        return `clice executable not found on PATH: ${executable} — check 'clice.executable'.`;
    }
    return undefined;
}

/// A startServer pass is in flight / another was requested meanwhile. A
/// restart during a slow start would otherwise no-op: start() on a
/// Starting client returns the existing start promise, never re-running
/// the factory with the new settings.
let restarting = false;
let restartQueued = false;

function takeQueuedRestart(): boolean {
    const queued = restartQueued;
    restartQueued = false;
    return queued;
}

// Start, or restart when running, and stop while clice.enable is off. Serves
// initial activation, the restart command, the settings-changed prompt and
// clice.enable alike, so a user can always recover from a bad configuration
// without reloading the window.
async function startServer(context: ExtensionContext): Promise<void> {
    if (!client) {
        return;
    }
    if (restarting) {
        restartQueued = true;
        return;
    }
    restarting = true;
    try {
        do {
            // Stop before validating: the LSP shutdown tells the server to
            // exit (in socket mode that is the user's external server), so
            // validation must look at what is reachable afterwards. A
            // library-initiated restart after a crash may still be starting:
            // renewing under it would leave it running unsupervised, so it
            // is joined and stopped too.
            try {
                if (client.current.state === State.Starting) {
                    await client.current.start();
                }
            } catch {
                // A start that fails leaves nothing to stop.
            }
            try {
                if (client.isRunning()) {
                    await client.current.stop();
                }
            } catch {
                // Stopping a hung server times out; start fresh regardless.
            }
            if (!enabled()) {
                // No successor's spawn retires one that ignored the stop.
                const channel = client.current.outputChannel;
                await retireChild((line) => {
                    channel.appendLine(line);
                });
                continue;
            }
            const problem = await validateSettings(context);
            if (problem) {
                void window.showErrorMessage(`clice: ${problem}`);
                continue;
            }
            client.renew();
            try {
                await client.current.start();
            } catch (error) {
                const message = error instanceof Error ? error.message : String(error);
                void window.showErrorMessage(`clice failed to start: ${message}`);
            } finally {
                pendingSocket?.destroy();
                pendingSocket = undefined;
            }
        } while (takeQueuedRestart());
    } finally {
        restarting = false;
    }
}

/// The server asks for a restart when what it was started on changes (its
/// configuration file, the build); a server spawned here is restarted as the
/// restart command does. One in socket mode is the user's: the extension can
/// only reconnect to it, so it is not declared and the server tells the user.
const restartFeature: StaticFeature = {
    fillClientCapabilities(capabilities: ClientCapabilities) {
        let socket = false;
        try {
            socket = getSetting().mode === "socket";
        } catch {
            // An invalid setting stops the start before the capabilities.
        }
        if (!socket) {
            const experimental = (capabilities.experimental ?? {}) as Record<string, unknown>;
            capabilities.experimental = { ...experimental, restartServer: true };
        }
    },
    initialize: () => undefined,
    getState: () => ({ kind: "static" }),
    clear: () => undefined,
};

/// The value of clice.enable the server follows. VS Code also reports a change
/// in a scope another outranks, which changes nothing.
let following = true;

/// Set while a restart is offered: a change before the user answers joins
/// the offer instead of stacking another one, as saving on every pause would.
let offering = false;

async function offerRestart(message: string, context: ExtensionContext) {
    if (offering) {
        return;
    }
    offering = true;
    try {
        const choice = await window.showInformationMessage(message, "Restart Server");
        if (choice === "Restart Server") {
            await startServer(context);
        }
    } finally {
        offering = false;
    }
}

async function onSettingsChanged(
    event: vscode.ConfigurationChangeEvent,
    context: ExtensionContext,
) {
    if (event.affectsConfiguration("clice.enable") && enabled() !== following) {
        following = enabled();
        // Restarted on the settings as they are now, the launch settings too.
        await startServer(context);
        return;
    }
    if (!enabled()) {
        return;
    }
    const launchSettings = [
        "clice.executable",
        "clice.mode",
        "clice.host",
        "clice.port",
        "clice.serverEnv",
        "clice.initializationOptions",
    ];
    if (launchSettings.some((setting) => event.affectsConfiguration(setting))) {
        await offerRestart("clice server settings changed.", context);
    }
}

export async function activate(context: ExtensionContext) {
    // The manifest has no workspaceContains event, not even for a root
    // clice.toml: with background indexing, activating is a real cost, and
    // monorepos and vendored checkouts hold C++ the user never opens. Until a
    // file of a language it serves is opened or a clice command is run there is no
    // server; accepted.
    const channel = window.createOutputChannel("clice", { log: true });
    const traceChannel = new TraceChannel();
    context.subscriptions.push(channel, traceChannel);

    void vscode.commands.executeCommand("setContext", "clice.languages", LANGUAGES);
    const documentSelector = LANGUAGES.map((language) => ({ scheme: "file", language }));
    const inactive = registerInactiveRegions(() => client, context);
    const includes = registerIncludeCompletion(() => client, documentSelector, context);
    const clientOptions: LanguageClientOptions = {
        documentSelector,
        // Read at every start, as the launch settings are.
        initializationOptions: () =>
            vscode.workspace.getConfiguration("clice").get<object>("initializationOptions"),
        outputChannel: channel,
        traceOutputChannel: traceChannel,
        stdioOptions: serverOutput,
        middleware: {
            provideDocumentSemanticTokens: inactive.full,
            provideDocumentSemanticTokensEdits: inactive.edits,
            // Space triggers exist only for the module names after `import `
            // and `module `. This guard is intentionally stricter than the
            // server-side detection (exact single-space forms only): it
            // merely avoids request round-trips, while the server
            // independently answers space triggers elsewhere with an empty
            // list.
            // The source actions switching contexts and configurations are
            // for editors without this extension's UI for them, which also
            // refreshes what VS Code caches of the document on a switch.
            provideCodeActions: async (document, range, context, token, next) => {
                const actions = await next(document, range, context, token);
                return actions?.filter(
                    (action) =>
                        !(action instanceof vscode.CodeAction) ||
                        !action.kind?.value.startsWith("source.clice."),
                );
            },
            provideCompletionItem: async (document, position, context, token, next) => {
                if (context.triggerCharacter === " ") {
                    const line = document.lineAt(position.line).text.slice(0, position.character);
                    const trimmed = line.trimStart();
                    if (
                        trimmed !== "import " &&
                        trimmed !== "export import " &&
                        trimmed !== "module "
                    ) {
                        return [];
                    }
                }
                return includes(document, position, context, token, next);
            },
        },
    };

    const serverOptions = makeServerOptions(context, channel);
    client = new ClientHandle(() => {
        const created = new LanguageClient("clice", "clice", serverOptions, clientOptions);
        created.registerFeature(restartFeature);
        created.onRequest("clice/restartServer", () => {
            void startServer(context);
            return null;
        });
        return created;
    });

    context.subscriptions.push(
        registerCommand("clice.restart", () => startServer(context)),
        vscode.workspace.onDidChangeConfiguration((event) => {
            void onSettingsChanged(event, context);
        }),
        client.onDidChangeState((event) => {
            if (event.newState === State.Stopped) {
                inactive.clear();
            }
        }),
    );

    const indexingStatusBar = registerBackgroundIndexing(client, context);
    registerBuildConfiguration(client, context);
    registerCompileCommand(client, context);
    registerCompilationContext(client, context);
    registerConflictCheck(client, context);
    registerCounterparts(client, context);
    registerAliasRedirect(context);
    registerRefactorCommands(context);

    following = enabled();
    await startServer(context);

    // Exposed for E2E tests to exercise custom requests directly.
    return { client, indexingStatusBar };
}

// The extension host gives deactivate 5 s and then exits, leaving the
// server behind; one still saving would hold the index lock against the
// next window's server, so the wait for its exit spends the rest.
export async function deactivate(): Promise<void> {
    deactivating = true;
    if (client?.isRunning()) {
        await client.current.stop(2_000).catch(() => undefined);
    }
    if (child) {
        await exitsWithin(child, 2_500);
    }
}
