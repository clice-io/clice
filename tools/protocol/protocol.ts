/// Typed definitions of clice's custom LSP extensions — the single source
/// shared by the test harness and the VSCode extension. Protocol shapes
/// mirror src/server/extension.h (camelCase in the protocol).

import { NotificationType, RequestType, RequestType0 } from "vscode-languageserver-protocol";

/// A selectable compilation context of a file.
export interface ContextItem {
    label: string;
    description: string;

    /// Host source file (header contexts) or the file itself (source
    /// compile configurations).
    uri: string;

    /// For header contexts: which place the host's compile enters the
    /// header this context represents (0-based, in the order it does).
    /// Present only when it enters the header more than once.
    occurrence?: number;

    /// For source compile configurations: canonical hash identifying the
    /// CDB entry. Pass it back in switchContext to select this entry.
    commandHash?: string;
}

export interface QueryContextParams {
    uri: string;
    offset?: number;
}

export interface QueryContextResult {
    contexts: ContextItem[];
    total: number;

    /// Workspace state generation these results were computed against.
    /// Pass it back in switchContext to detect stale listings.
    epoch: number;
}

export const QueryContextRequest = new RequestType<QueryContextParams, QueryContextResult, void>(
    "clice/queryContext",
);

export interface CurrentContextParams {
    uri: string;
}

/// The command line an open document compiles with, as its database or
/// rule writes it with the rules of clice.toml applied, naming the
/// document, and where it comes from.
export interface CompileCommand {
    /// Where the command comes from: an entry of a compilation database,
    /// the command of a source including the header, the default_command
    /// of a rule, the command of a unit nearby, or clice's own.
    source: "database" | "host" | "default" | "borrowed" | "fallback";

    /// The file whose command it borrows: a header's host, the unit a
    /// borrowed command comes from when the source is not one of the build
    /// yet (a saved source joined it with the command it borrowed).
    from: string | null;

    directory: string;
    arguments: string[];

    /// Why the compiler of the command could not be queried, which left the
    /// arguments clang's own reading of the command; null when it was.
    queryFailure: string | null;
}

export interface CurrentContextResult {
    /// The context the file compiles under, as queryContext lists it:
    /// the user's choice, else the one picked automatically; null when
    /// the file borrows no context and has no entry of its own.
    context: ContextItem | null;

    /// Whether no choice of the user's is in force.
    automatic: boolean;

    /// The user's choice while it does not hold — its host left the build or
    /// no longer includes the file, or its command is gone: it waits, and
    /// applies again once it holds. Meanwhile the file compiles in the
    /// automatic context.
    inactiveChoice?: ContextItem | null;

    /// The command the document compiles with; null when it is not open.
    command: CompileCommand | null;

    /// The listing generation it answers under (QueryContextResult.epoch):
    /// a listing of another epoch is out of date.
    epoch: number;

    /// Whether the file's answers show, beside its own context, the code
    /// its other contexts compile (clice/showOtherContexts).
    otherContexts: boolean;
}

export const CurrentContextRequest = new RequestType<
    CurrentContextParams,
    CurrentContextResult,
    void
>("clice/currentContext");

export interface SwitchContextParams {
    uri: string;
    contextUri: string;

    /// Include occurrence to pin (header contexts, 0-based).
    occurrence?: number;

    /// Canonical CDB entry hash to pin (source files with multiple
    /// compile commands).
    commandHash?: string;

    /// Epoch of the queryContext result this choice came from. When set
    /// and the workspace has changed since, the switch is rejected with
    /// stale = true and the client should re-query.
    epoch?: number;
}

export interface SwitchContextResult {
    success: boolean;

    /// The request referenced an outdated queryContext listing.
    stale: boolean;
}

export const SwitchContextRequest = new RequestType<SwitchContextParams, SwitchContextResult, void>(
    "clice/switchContext",
);

/// clice/resetContext: drop the user's choice, back to the automatic one.
export interface ResetContextParams {
    uri: string;
}

export const ResetContextRequest = new RequestType<ResetContextParams, SwitchContextResult, void>(
    "clice/resetContext",
);

/// clice/showOtherContexts: whether a file's answers show, beside its own
/// context, the code its other contexts compile — the default —, or its
/// own context alone. Kept while the server runs.
export interface ShowOtherContextsParams {
    uri: string;
    show: boolean;
}

export const ShowOtherContextsRequest = new RequestType<
    ShowOtherContextsParams,
    SwitchContextResult,
    void
>("clice/showOtherContexts");

/// The build the links in the active configuration's database paths
/// resolve to (rules with `resolve_symlinks`).
export interface LinkedBuild {
    /// The configuration naming these databases directly, whose index the
    /// build shares; empty when none does.
    configuration: string;

    /// The URIs of the databases the links resolve to, in priority order.
    databases: string[];
}

/// clice/listConfigurations: the build configuration menu (the distinct
/// `configuration` tags of the rules) and the names the selection layers
/// hold.
export interface ListConfigurationsResult {
    /// Declared tags in declaration order; empty when the rules declare none.
    configurations: string[];

    /// The configuration this server process runs.
    active: string;

    /// The build this server process runs, when the active configuration
    /// follows links; null otherwise.
    build: LinkedBuild | null;

    /// The persisted selection, applied at the next server start; empty
    /// when none was made.
    selected: string;

    /// The configuration active when nothing selects one.
    defaultConfiguration: string;
}

/// clice/listConfigurations: the menu of the project serving `uri`;
/// without one, of the first project over a folder.
export interface ListConfigurationsParams {
    uri?: string;
}

export const ListConfigurationsRequest = new RequestType<
    ListConfigurationsParams,
    ListConfigurationsResult,
    void
>("clice/listConfigurations");

/// clice/switchConfiguration: persist `name` as the selected configuration.
/// The running server keeps its configuration; it asks for the restart that
/// applies the choice (RestartServerRequest).
export interface SwitchConfigurationParams {
    name: string;
    /// The project, as in ListConfigurationsParams.
    uri?: string;
}

export interface SwitchConfigurationResult {
    success: boolean;

    /// Why the selection was refused, for the user; null on success.
    reason: string | null;
}

export const SwitchConfigurationRequest = new RequestType<
    SwitchConfigurationParams,
    SwitchConfigurationResult,
    void
>("clice/switchConfiguration");

/// clice/restartServer, server to client: what the server was started on
/// changed, and only a new server applies it. Sent to a client that declared
/// `experimental.restartServer` at initialize; it restarts the server.
export interface RestartServerParams {
    /// What changed, for the user.
    reason: string;
}

export const RestartServerRequest = new RequestType<RestartServerParams, null, void>(
    "clice/restartServer",
);

/// clice/counterparts: the files `uri` pairs with — a header's sources, a
/// source's headers, a module's interface and implementation units — best
/// first.
export interface CounterpartsParams {
    uri: string;
}

export interface Counterpart {
    uri: string;

    /// What pairs it with the file, for the user to read ("same name",
    /// "defines 12 of 15 declarations").
    reasons: string[];
}

export interface CounterpartsResult {
    candidates: Counterpart[];

    /// The candidate to go to without asking; null when the user should
    /// pick, and when there is none.
    preferred: string | null;
}

export const CounterpartsRequest = new RequestType<CounterpartsParams, CounterpartsResult, void>(
    "clice/counterparts",
);

export type IndexingAction = "status" | "pause" | "resume" | "toggle" | "reindex";

/// clice/indexing: inspect or control background indexing. `uri` targets the
/// project serving that document; omitted targets all loaded projects.
export interface IndexingParams {
    action: IndexingAction;
    uri?: string;
}

export interface IndexingResult {
    paused: boolean;
    manual: boolean;
    leases: number;
    running: boolean;
    queued: number;
}

export const IndexingRequest = new RequestType<IndexingParams, IndexingResult, void>(
    "clice/indexing",
);

/// clice/indexingState, server to client: emitted whenever the effective
/// background indexing pause state changes across served projects.
export interface IndexingStateParams {
    paused: boolean;
    manual: boolean;
    leases: number;
}

export const IndexingStateNotification = new NotificationType<IndexingStateParams>(
    "clice/indexingState",
);

/// clice/internal/poll — TEST-ONLY, not a stable API. Runs one look at the
/// disk (the databases, or the files and the default-command sources) and
/// responds only once the changes are applied, so tests can
/// disable the polling loops and get "change disk → poll → assert"
/// determinism with zero sleeps. Absent from capabilities and user docs.
export interface PollParams {
    /// Which loop to tick: "cdb" or "workspace".
    loop: "cdb" | "workspace";
    /// CDB loop only; defaults to true. A forced tick reloads unconditionally,
    /// skipping the (size, mtime) stamp gate and the two-tick stability
    /// debounce, so one request applies a change deterministically. `false`
    /// runs the production tick: a rewrite is noticed only through its stamp,
    /// and a changed stamp must hold for two consecutive ticks to reload.
    force?: boolean;
}

export interface PollResult {
    /// How many changes the look applied: changed files, database reloads
    /// that changed a build, projects whose default sources changed.
    events: number;
}

export const PollRequest = new RequestType<PollParams, PollResult, void>("clice/internal/poll");

/// Test hook (clice/internal/logFlood): emit `count` info-level log lines
/// of roughly `size` bytes each, tagged stderr-flood with a running index.
/// Gives backpressure tests a deterministic volume source.
export interface LogFloodParams {
    count: number;
    size: number;
}

export interface LogFloodResult {
    emitted: number;
}

export const LogFloodRequest = new RequestType<LogFloodParams, LogFloodResult, void>(
    "clice/internal/logFlood",
);

/// clice/internal/stats — TEST-ONLY, not a stable API. Ownership gauges
/// for memory-lifecycle regression tests: each leak class is pinned by a
/// deterministic counter instead of brittle RSS assertions; and the counts
/// of freshness checks, which pin what a request looks at.
export interface StatsResult {
    pchLoadedIndexes: number;
    pchIndexBytes: number;
    indexInmemoryShards: number;
    indexShardContentBytes: number;
    lastSaveShards: number;
    pendingTmpFiles: number;
    pchCacheEntries: number;
    headerContexts: number;
    synthesizedContexts: number;
    sessions: number;
    /// Freshness checks of files answered by a look at the disk, and from a
    /// look not yet due.
    checksLooked: number;
    checksTrusted: number;
    /// Preprocessor passes that looked for a unit's imports.
    importScans: number;
    /// Whether no project has background indexing queued or running: what
    /// the index serves is all it will serve until the next change.
    indexIdle: boolean;
    /// The builds each file went through, while test hooks are on.
    builds: FileBuilds[];
    /// The process ids of the workers in service, by kind.
    workers: { stateful: number[]; stateless: number[] };
}

export interface FileBuilds {
    uri: string;
    compile: number;
    pch: number;
    pcm: number;
    index: number;
}

export const StatsRequest = new RequestType0<StatsResult, void>("clice/internal/stats");

/// clice/internal/sync — TEST-ONLY, present while CLICE_TEST_HOOKS=1.
/// Answers once the server has no work left: no other request of the editor
/// unanswered, no compile, PCH or PCM build and no index pass in flight or
/// queued, a pass's save included, and no removed folder still shutting
/// down. The metadata save that follows a build is not waited for; a test
/// needing what is on disk stops the server.
export interface SyncParams {
    /// How long after the request to answer with the work still pending, four
    /// minutes by default; a poll runs to its end first.
    deadlineMs?: number;
    /// Tick the workspace loop first, so changes on disk are part of the work
    /// waited for.
    poll?: boolean;
}

export interface SyncResult {
    /// URIs of the files whose latest index attempt failed for good.
    failed: string[];
    /// Index state remains that no save committed.
    unsaved: boolean;
    /// What still ran at the deadline, one line each; empty once idle.
    pending: string[];
}

export const SyncRequest = new RequestType<SyncParams, SyncResult, void>("clice/internal/sync");

/// The builds a hold can park the reply of.
export type BuildKind = "compile" | "pch" | "pcm" | "index";

/// clice/internal/hold — TEST-ONLY, present while CLICE_TEST_HOOKS=1.
/// Parks the next reply of a build of `kind` for the file between its arrival
/// and its delivery: to the server the build is still in flight.
/// clice/internal/held announces the parked reply; clice/internal/release
/// lets it go on, or drops a hold no reply reached.
export interface HoldParams {
    kind: BuildKind;
    uri: string;
}

export interface HoldResult {
    id: number;
}

export const HoldRequest = new RequestType<HoldParams, HoldResult, void>("clice/internal/hold");

/// clice/internal/gate — TEST-ONLY, present while CLICE_TEST_HOOKS=1.
/// Parks the work of the next request named `request` for the file in its
/// worker, where the work starts: the worker is busy with it. `request` is
/// the worker request's name as its crash tag spells it ("compile",
/// "completion", "signatureHelp", "format", "buildPch", "compileUnit",
/// "hover"). The reply is a hold id: clice/internal/held announces the
/// park, clice/internal/release lets the work go on.
export interface GateParams {
    request: string;
    uri: string;
}

export const GateRequest = new RequestType<GateParams, HoldResult, void>("clice/internal/gate");

/// What the server's background loops do that a test waits for: the
/// database loop applied a changed compilation database, the disk loop's
/// looks found files changed, a checkpoint committed index shards, the
/// sources loop found a compiler that could not be asked answer.
export type LoopEvent =
    | "databaseChange"
    | "diskChange"
    | "checkpoint"
    | "compilersAnswered"
    | "writerPromoted"
    | "snapshotRefreshed";

/// clice/internal/watch — TEST-ONLY, present while CLICE_TEST_HOOKS=1.
/// Watches for the next `event` after it is placed. The reply is a hold id:
/// clice/internal/held announces the event.
export interface WatchParams {
    event: LoopEvent;
}

export const WatchRequest = new RequestType<WatchParams, HoldResult, void>("clice/internal/watch");

export interface ReleaseParams {
    id: number;
}

export type ReleaseResult = Record<string, never>;

export const ReleaseRequest = new RequestType<ReleaseParams, ReleaseResult, void>(
    "clice/internal/release",
);

export interface HeldParams {
    id: number;
}

export const HeldNotification = new NotificationType<HeldParams>("clice/internal/held");

/// The keys of a protocol type, for pinning a live reply's shape against the
/// hand-written C++ struct: the listing is checked complete at compile
/// time (a key the type gains must be added here), and a test compares it
/// with the reply's `Object.keys`.
export function protocolKeys<T>() {
    return <const K extends readonly (keyof T)[]>(
        keys: Exclude<keyof T, K[number]> extends never ? K : never,
    ): readonly (keyof T)[] => keys;
}
