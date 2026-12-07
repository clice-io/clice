/// An answers test: its script asks a client about the code as the case
/// wrote it, once on `clice inspect` and once on a real server, each over
/// its own copy, and the two must show the same.

import * as proto from "vscode-languageserver-protocol";
import { Workspace } from "../../client/workspace.ts";
import { runCommand } from "../cli/run.ts";
import { withTimeout } from "../../promise.ts";
import { Inspect } from "../inspect/inspect.ts";
import type { Client } from "../render/client.ts";
import { block, type ShowOptions, type Shown } from "../render/shown.ts";
import { plain, type Table } from "../render/value.ts";
import { gateLogs, keepLogs, type Started } from "../logs/logs.ts";
import { Serve } from "../server/serve.ts";
import { announceFailure, SCRIPT_DEADLINE_MS, StepRecord, throwFailures } from "../server/steps.ts";
import { at, type MarkerAnchor, type TextAnchor } from "./anchors.ts";
import type { Case } from "./case.ts";
import { Disk } from "./disk.ts";
import { Output, writeSnapshot, type Blocks } from "./output.ts";
import { Processes } from "./processes.ts";
import { copyRoot, HEADER, materialize, removeCopies, SOURCE, writeDatabases } from "./project.ts";
import { testName, type AnswersOptions, type Registered } from "./script.ts";

/// The requests an answers test asks, the same on both clients.
const REQUESTS = [
    "hover",
    "completion",
    "signatureHelp",
    "highlights",
    "selectionRange",
    "codeActions",
    "definition",
    "declaration",
    "typeDefinition",
    "implementation",
    "references",
    "callHierarchy",
    "typeHierarchy",
    "incomingCalls",
    "outgoingCalls",
    "supertypes",
    "subtypes",
    "semanticTokens",
    "inlayHints",
    "foldingRanges",
    "documentSymbols",
    "documentLinks",
    "counterparts",
    "workspaceSymbols",
    "formatting",
    "prepareRename",
    "rename",
    "templateResolver",
] as const;

export type Requests = Pick<Client, (typeof REQUESTS)[number]>;

export interface AnswersContext extends Requests {
    /// A block of the output: what a request answers, passed as the request
    /// itself, `a.show(m.name, a.hover(m))`; text or lines; or a record of
    /// these, one block each.
    show(label: string, value: Shown, options?: ShowOptions): Promise<void>;
    /// The markers of the case's sources, in path and source order.
    markers(): readonly MarkerAnchor[];
    marker(name: string): MarkerAnchor;
    at(file: string, anchor: string): TextAnchor;
}

/// The client the answers render for: versioned edits, markdown hover
/// cards, snippets, insert-and-replace ranges, markdown documentation,
/// inlay hint label parts, code actions shown disabled with the reason.
export const EDITOR_CAPABILITIES: proto.ClientCapabilities = {
    workspace: { workspaceEdit: { documentChanges: true } },
    textDocument: {
        hover: { contentFormat: ["markdown", "plaintext"] },
        completion: {
            completionItem: {
                snippetSupport: true,
                insertReplaceSupport: true,
                documentationFormat: ["markdown", "plaintext"],
            },
        },
        inlayHint: {},
        codeAction: { disabledSupport: true },
        rename: { prepareSupport: true },
        publishDiagnostics: { relatedInformation: true },
        documentSymbol: {
            hierarchicalDocumentSymbolSupport: true,
            symbolKind: { valueSet: Object.values(proto.SymbolKind) },
        },
    },
};

/// What one client showed, and the same rendered whole: what the two must
/// agree on beyond what shows.
interface Shows {
    output: Output;
    compared: Output;
}

function contextOf(c: Case, client: Client, root: string, shows: Shows): AnswersContext {
    const requests = Object.fromEntries(
        REQUESTS.map((name) => [name, client[name].bind(client)]),
    ) as unknown as Requests;
    return {
        ...requests,
        async show(label, value, options = {}) {
            const parts = new Set(options.parts);
            shows.output.block(label, await block(value, { parts, full: false }, root, label));
            shows.compared.block(label, await block(value, { parts, full: true }, root, label));
        },
        markers: () => c.markers,
        marker: (name) => markerOf(c, name),
        at,
    };
}

export function markerOf(c: Case, name: string): MarkerAnchor {
    const found = c.markers.find((marker) => marker.name === name);
    if (found === undefined) {
        throw new Error(`${c.id}: no marker §(${name})`);
    }
    return found;
}

function gateCompile(c: Case, client: string, errors: readonly string[]): void {
    if (errors.length > 0 && c.project.compiles !== false) {
        throw new Error(
            `${c.id}: the code does not compile cleanly on ${client}:\n  ${errors.join("\n  ")}`,
        );
    }
    if (errors.length === 0 && c.project.compiles === false) {
        throw new Error(
            `${c.id}: project.toml says compiles = false, but the code compiles cleanly on ${client}`,
        );
    }
}

/// The index answers each whole-document feature asked as the AST does
/// (index_answers.ts).
function gateIndex(c: Case, differences: readonly string[]): void {
    if (differences.length > 0) {
        throw new Error(
            `${c.id}: the index answers differently from the AST:\n  ${differences.join("\n  ")}`,
        );
    }
}

/// A fresh copy of the case, its databases written.
function copy(c: Case, prefix: string): { root: string; copied: string[] } {
    const root = copyRoot(prefix);
    const copied = materialize(c.dir, root);
    writeDatabases(c.project, copied, root);
    return { root, copied };
}

/// Keep the copy's logs and remove it; returns what failed.
async function remove(c: Case, root: string): Promise<Error[]> {
    keepLogs(c.id, root);
    if (process.env["CLICE_KEEP_WORKSPACE"] === undefined) {
        return removeCopies(root);
    }
    console.log(`workspace kept at ${root}`);
    return [];
}

async function onInspect(
    c: Case,
    name: string,
    options: AnswersOptions,
    fn: (a: AnswersContext) => Promise<void>,
): Promise<Shows> {
    const { root, copied } = copy(c, "clice-inspect-");
    const client = new Inspect(root, c.markers, {
        sources: copied.filter((file) => SOURCE.test(file)),
        config: options.config,
        compareIndex: true,
    });
    const shows: Shows = { output: new Output(), compared: new Output() };
    const indexed: Started[] = [];
    const run = async (): Promise<void> => {
        // inspect reads an index where one was built, as every process
        // resolving a header does.
        if (options.indexing === true) {
            const index = await runCommand(root, ["index"]);
            indexed.push({ label: index.label, pid: index.pid, stderr: index.stderr });
            if (index.status !== 0) {
                throw new Error(`clice index failed:\n${index.stderr}`);
            }
        }
        await fn(contextOf(c, client, root, shows));
        // FIXME: importers are left out of inspect's errors: a case whose only
        // errors sit in importers fails here under compiles: false as compiling
        // cleanly.
        gateCompile(c, "clice inspect", await client.compileErrors());
        gateIndex(c, client.indexDifferences());
    };
    const processes = new Processes();
    let failure: { error: unknown } | undefined;
    try {
        await withTimeout(processes.run(run), SCRIPT_DEADLINE_MS, "the test hung");
    } catch (error) {
        failure = { error };
        announceFailure(`${name} on clice inspect`, error);
    }
    await processes.end();
    client.close();
    const gated = [
        ...gateLogs(root, [...indexed, ...client.started], {}, failure !== undefined),
        ...(await remove(c, root)),
    ];
    throwFailures(failure, gated);
    return shows;
}

/// The server opens every source, module interfaces first and the entry
/// last, then every marked header, before the script asks.
function opened(c: Case, copied: readonly string[]): string[] {
    const rank = (file: string): number =>
        /^main\.[a-z]+$/.test(file) ? 2 : file.endsWith(".cppm") ? 0 : 1;
    const sources = copied
        .filter((file) => SOURCE.test(file))
        .sort((a, b) => rank(a) - rank(b) || (a < b ? -1 : 1));
    const headers = [...new Set(c.markers.map((marker) => marker.path))]
        .filter((file) => HEADER.test(file))
        .sort();
    return [...sources, ...headers];
}

async function onServer(
    c: Case,
    name: string,
    options: AnswersOptions,
    fn: (a: AnswersContext) => Promise<void>,
): Promise<Shows> {
    const { root, copied } = copy(c, "clice-answers-");
    const workspace = new Workspace(root);
    const steps = new StepRecord();
    const s = new Serve(
        workspace,
        {
            capabilities: EDITOR_CAPABILITIES,
            ...(options.positionEncoding === undefined
                ? {}
                : { positionEncoding: options.positionEncoding }),
            ...(options.config === undefined ? {} : { config: options.config }),
            ...(options.indexing === true ? {} : { lastRule: { background_index: false } }),
        },
        { marks: c.markers, steps, disk: new Disk(root, c.project, steps) },
    );
    const shows: Shows = { output: new Output(), compared: new Output() };
    const run = async (): Promise<void> => {
        await s.start();
        // Indexed before the files open: an open file's own compile stands
        // in for its index run, which a later open would race.
        if (options.indexing === true) {
            await s.indexed();
        }
        const errors: string[] = [];
        for (const file of opened(c, copied)) {
            errors.push(...(await s.errors(file)).map((error) => error.message));
        }
        gateCompile(c, "the server", errors);
        await fn(contextOf(c, s, root, shows));
        await s.stop();
    };
    const processes = new Processes();
    let failure: { error: unknown } | undefined;
    try {
        await withTimeout(processes.run(run), SCRIPT_DEADLINE_MS, "the test hung");
    } catch (error) {
        failure = { error };
        announceFailure(`${name} on the server`, error, steps);
    }
    const failed = failure !== undefined;
    const finished = await s.finish(failed);
    await processes.end();
    const gated = [
        ...finished,
        ...gateLogs(root, s.started(), {}, failed),
        ...(await remove(c, root)),
    ];
    throwFailures(failure, gated);
    return shows;
}

/// The blocks of each client under its name, for paths pinned apart: a
/// known-wrong reason then goes on the client that answers wrong.
function apart(inspect: Blocks, server: Blocks): Blocks {
    return new Map<string, Table>([
        ["inspect", Object.fromEntries(inspect)],
        ["server", Object.fromEntries(server)],
    ]);
}

/// Run an answers test on the clients it names; returns its blocks.
export async function runAnswers(
    c: Case,
    registered: Registered & { kind: "answers" },
): Promise<Blocks> {
    const { options, fn } = registered;
    const name = `${c.id} > ${testName(registered)}`;
    const only = options.paths;
    const runs: Promise<{ client: string; shows: Shows }>[] = [];
    if (only === undefined || !("server" in only)) {
        runs.push(onInspect(c, name, options, fn).then((shows) => ({ client: "inspect", shows })));
    }
    if (only === undefined || !("inspect" in only)) {
        runs.push(onServer(c, name, options, fn).then((shows) => ({ client: "server", shows })));
    }
    // Both run to the end, so neither outlives the test.
    const settled = await Promise.allSettled(runs);
    const rejected = settled.find((result) => result.status === "rejected");
    if (rejected !== undefined) {
        throw rejected.reason;
    }
    const [first, second] = settled.flatMap((result) =>
        result.status === "fulfilled" ? [result.value] : [],
    );
    if (first === undefined) {
        throw new Error(`${c.id}: the test runs on no client`);
    }
    const whole = ({ shows }: { shows: Shows }): string =>
        JSON.stringify([...shows.compared.blocks].map(([label, table]) => [label, plain(table)]));
    const separate = only !== undefined && "separate" in only;
    if (second !== undefined && separate && whole(first) === whole(second)) {
        throw new Error(`${c.id}: inspect and server agree; the paths are not separate`);
    }
    if (second === undefined || whole(first) === whole(second)) {
        return first.shows.output.blocks;
    }
    if (separate) {
        return apart(first.shows.output.blocks, second.shows.output.blocks);
    }
    const shown = ({ client, shows }: { client: string; shows: Shows }): string =>
        writeSnapshot(new Map([[client, shows.compared.blocks]]));
    throw new Error(
        `${c.id}: inspect and server answer differently\n${shown(first)}\n${shown(second)}`,
    );
}
