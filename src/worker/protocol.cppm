module clice:worker.protocol;

import :compile.compilation;
import :feature.document_links;
import :settings.settings;
import :feature.code_actions;
import :feature.code_completion;
import :feature.diagnostics;
import :feature.document_symbols;
import :feature.folding_ranges;
import :feature.hover;
import :feature.include_cleaner;
import :feature.inlay_hints;
import :feature.semantic_tokens;
import :index.symbol;
import :support.prelude;
import :syntax.header_context;
import :syntax.position;
import :syntax.token;
import :vfs.file_system;

namespace clice::worker {

/// Error codes attached to master-side dispatch failures. They mark expected
/// operational conditions — memory-pressure preemption, worker deaths and
/// restart windows — as opposed to real IPC breakage: callers must not
/// classify them as anomalies (see support/logging.cppm). The death itself is
/// already reported as a WorkerCrash anomaly by the pool.
///
/// A death fails every request in flight on the worker; the pool tells them
/// apart by the request the dying worker named (see crash_tag), so only the
/// request that crashed it is charged with it.
namespace dispatch_errc {

/// The request was deliberately cancelled: by its caller, or by the pool
/// taking its slot back for interactive work.
constexpr inline protocol::integer cancelled =
    static_cast<protocol::integer>(protocol::ErrorCode::RequestCancelled);

/// No live worker could take the request; it was never dispatched.
constexpr inline protocol::integer worker_unavailable = -33000;

/// This request killed its worker: the dying worker named it, or it ran
/// past the pool's deadline. The message says how the worker died.
constexpr inline protocol::integer worker_crashed = -33001;

/// The worker died of another request's crash, or died naming no request
/// while several were in flight: this one is not charged and safe to resend.
/// So is a query whose document's AST died with its worker before the query
/// was sent.
constexpr inline protocol::integer worker_lost = -33003;

/// The worker died naming no request while this one ran alone on it —
/// killed from outside (the OOM killer, a user), or crashed where it could
/// not report. Resend once; a request that dies this way twice is charged.
constexpr inline protocol::integer worker_died = -33004;

/// The worker's memory ran out: the pool killed it to free memory, or an
/// allocation failed in it. Error::data holds "memory" (bytes reached),
/// "alone" (whether no other request ran beside it), "named" (whether the
/// failing allocation occurred in this request), and "death" (the dead
/// incarnation's identity).
constexpr inline protocol::integer out_of_memory = -33006;

/// Background work was rejected before starting: free memory stayed below
/// the scheduler's admission floor with nothing running.
constexpr inline protocol::integer insufficient_memory = -33007;

}  // namespace dispatch_errc

/// True when a dispatch failure is an expected operational condition rather
/// than clice infrastructure breakage.
inline bool is_operational_error(const protocol::Error& error) {
    return error.code == dispatch_errc::cancelled ||
           error.code == dispatch_errc::worker_unavailable ||
           error.code == dispatch_errc::worker_crashed ||
           error.code == dispatch_errc::worker_lost || error.code == dispatch_errc::worker_died ||
           error.code == dispatch_errc::out_of_memory ||
           error.code == dispatch_errc::insufficient_memory;
}

/// The stderr line a dying worker writes to name the request it was
/// running: this prefix, then the request's crash_tag.
constexpr inline std::string_view crashed_in_marker = "clice worker crashed in: ";

/// How a dying worker names a request, and how the master recognizes its
/// own request in that line: the method and the file.
/// Requests a stateful worker runs side by side differ in one of them
/// unless they are the same work on the same document.
template <typename Params>
std::string crash_tag(const Params& params) {
    std::string tag(protocol::RequestTraits<Params>::method);
    tag += ' ';
    if constexpr(requires { params.path; }) {
        tag += params.path;
    } else {
        tag += params.file;
    }
    return tag;
}

/// Identity of the worker incarnation a crashed request died with, carried
/// in Error::data. One process death fails every request in flight on it;
/// a failure record (FailureRecord) counts each identity once, and the pool
/// finds the slot it names again (WorkerPool::exempt_death).
inline codec::dyn::Value death_identity(std::size_t index, unsigned generation, bool stateful) {
    return std::format("{}:{}:{}", stateful ? "sf" : "sl", index, generation);
}

/// The death identity attached to a worker death's error; empty when the
/// error carries none (locally synthesized failures).
inline std::string_view death_of(const protocol::Error& error) {
    if(error.data.has_value()) {
        if(auto id = error.data->get_string()) {
            return *id;
        }
        if(auto id = (*error.data)["death"].get_string()) {
            return *id;
        }
    }
    return {};
}

/// True for a worker link that closed under a request (broken pipe, dead
/// process), as opposed to an error the remote handler returned.
inline bool is_transport_error(const protocol::Error& error) {
    return error.code == static_cast<protocol::integer>(protocol::ErrorCode::ConnectionClosed);
}

/// Request the hover card at a point of an open file's AST, before it is
/// rendered (see feature::hover_info).
struct HoverParams {
    std::string path;
    uint32_t offset = 0;

    /// The project's settings, carried whole on every request — the worker
    /// holds no settings state and a change to them simply shows up on the
    /// next request. Features read their own section; no per-feature
    /// forwarding field is ever added here.
    Settings settings;
};

/// How a compile builds the TU index it sends, and where an index too
/// large for a message goes.
struct IndexRequest {
    /// Variant identities the master stores for the files this TU is
    /// expected to include, sorted (see index::TUIndexOptions).
    std::vector<std::uint64_t> known_variants;

    /// The keys of the instantiations the master holds for those files,
    /// sorted (see index::TUIndexOptions).
    std::vector<std::uint64_t> known_instantiations;

    /// What the rules say of function bodies: those the compile skips and
    /// the index leaves out (CompilationParams::function_bodies).
    FunctionBodyRules function_bodies;

    /// Where the worker writes an index too large for an IPC message: a
    /// transfer path of the master's store.
    std::string output_path;
};

/// Parameters for stateful compilation (builds AST, publishes diagnostics).
struct CompileParams {
    std::string path;
    int version;
    /// The document's bytes (Session::source).
    std::string bytes;
    std::string directory;
    /// See CompilationInput::project_root.
    std::string project_root;
    std::vector<std::string> arguments;
    /// Files on disk the command hides (Resolution::hidden).
    vfs::HiddenFiles hidden;
    /// Files the command names that exist only in memory (path, content):
    /// a header context's synthesized fragments.
    SynthesizedFiles synthesized;
    std::pair<std::string, uint32_t> pch;
    std::unordered_map<std::string, std::string> pcms;

    /// Conditional levels left open by the PCH's preamble (1 = branch
    /// inactive), seeding the main compile's inactive-region scan.
    std::vector<std::uint8_t> open_conditionals;

    /// Inactive regions of the preamble share (byte-offset pairs up to the
    /// PCH bound), read from the PCH's pch.idx index. The worker only
    /// scans past the bound, yet serves semantic tokens for the whole file.
    std::vector<std::uint32_t> preamble_inactive_regions;

    /// Paths to the `.pch.idx` blobs of the loaded preamble PCH and its
    /// chained base PCH (empty when absent), read on demand by the stateful
    /// worker for include-cleaner analysis and cached across edits.
    std::string preamble_index_path;
    std::string base_index_path;

    /// Effective include-cleaner configuration for this document.
    feature::IncludeCleanerConfig include_cleaner;

    IndexRequest indexing;

    /// Run clang-tidy over the parse with this frozen configuration.
    std::optional<tidy::TidyParams> tidy;

    /// See CompilationParams::skip_bodies.
    bool skip_bodies = false;
};

/// Status of a stateful compile. Anything but `Done` is a non-result: the
/// master must not commit the result to the session or record
/// dependencies — doing so freezes the document on a product that never
/// existed. A setup failure's diagnostics say why it failed.
enum class CompileStatus : uint8_t {
    /// The parse produced a usable product — a complete AST, or a fatal
    /// error whose diagnostics describe the user's code.
    Done,
    /// The parse was interrupted (outdated attempt).
    Cancelled,
    /// The frontend failed before parsing began: bad invocation, or a
    /// prebuilt input (PCH/PCM) clang could not read. Whether the consumed
    /// PCH is at fault is a separate signal (pch_consume_failure).
    SetupFail,
};

struct CompileResult {
    CompileStatus status = CompileStatus::Done;

    /// What clang said of the consumed PCH when the parse failed on it: the
    /// messages of the diagnostics pointing at it, which name the blob's path
    /// or are AST-deserialization errors naming no other prebuilt input.
    /// Set whether the reader rejected the blob at setup or hit a fatal error
    /// past it (a Done status with real, publishable diagnostics). Either way
    /// the PCH is at fault: the master retracts the pair and rebuilds it
    /// instead of trusting it until the preamble changes. Empty when the
    /// parse did not fail on the PCH.
    std::string pch_consume_failure;

    int version;
    std::vector<feature::FileDiagnostic> diagnostics;
    /// The errors of the parse (feature::count_errors), which the
    /// self-containment check compares.
    std::uint32_t errors = 0;
    /// Milliseconds since epoch, sampled before the compile started. Files
    /// whose mtime is past this moment may differ from what the build read.
    std::int64_t started_at = 0;
    std::vector<ReportedInput> deps;
    /// Serialized TUIndex of the focus file.
    std::vector<std::byte> tu_index_data;

    /// See CompileUnitResult::index_in_file.
    bool index_in_file = false;

    /// The focus file's code the preprocessor skipped (flat begin/end
    /// offset pairs, see InactiveScan).
    std::vector<std::uint32_t> inactive_regions;
};

/// Build the PCH of a preamble and its paired pch.idx index, or that of a
/// whole file the build precompiles for other files.
struct BuildPCHParams {
    std::string file;
    std::string directory;
    /// See CompilationInput::project_root.
    std::string project_root;
    std::vector<std::string> arguments;
    /// Files on disk the command hides (Resolution::hidden).
    vfs::HiddenFiles hidden;
    /// Files the command names that exist only in memory (path, content):
    /// a header context's synthesized fragments.
    SynthesizedFiles synthesized;

    /// The bytes of the document whose preamble is built, remapped over the
    /// file up to `preamble_bound`, a place in their text.
    std::string bytes;
    uint32_t preamble_bound = UINT32_MAX;

    /// Build the PCH of the whole file as it is on disk: a precompiled
    /// header the build declares (Project::pch_writer). bytes and
    /// preamble_bound are unused.
    bool whole_file = false;

    /// The precompiled header the build declares for the command, built by
    /// clice: the preamble's PCH is built over it and chains onto it. Empty
    /// for none.
    std::string pch;

    /// Every built module's PCM (module name -> PCM path), where the
    /// preamble's imports load theirs from.
    std::unordered_map<std::string, std::string> pcms;

    /// See CompilationParams::skip_bodies.
    bool skip_bodies = false;

    /// See CompilationParams::modular.
    bool modular = false;

    /// Tmp path allocated by the master's store; the master commits
    /// (fsync + atomic rename) after the worker reports success.
    std::string output_path;

    /// Tmp path for the paired `.pch.idx` blob: full preamble state + TU
    /// index for a preamble PCH, or header pragmas alone for a whole-file
    /// base PCH.
    std::string aux_output_path;

    /// A whole file's build is the compile of the unit writing the header,
    /// under the unit's own command: it sends the unit's TU index, as the
    /// unit's compile would (CompileUnitParams::index). A preamble's build
    /// always writes its own.
    bool index = false;

    /// For a whole-file PCH that is also its writing unit's compile
    /// (`whole_file && index`), how the unit's TU index is built and where
    /// an oversized transfer goes.
    IndexRequest indexing;
};

/// Build the PCM of a unit providing a module, under one of its commands.
struct BuildPCMParams {
    std::string file;
    std::string directory;
    /// See CompilationInput::project_root.
    std::string project_root;
    std::vector<std::string> arguments;
    /// Files on disk the command hides (Resolution::hidden).
    vfs::HiddenFiles hidden;

    std::string module_name;

    /// Transitive PCM dependencies (module name -> PCM path).
    std::unordered_map<std::string, std::string> pcms;

    /// The precompiled header the build declares for the command, built by
    /// clice; empty for none.
    std::string pch;

    /// Tmp path allocated by the master's store (see BuildPCHParams).
    std::string output_path;

    /// The build under the unit's own command is the unit's compile: it
    /// sends the unit's TU index, as the unit's compile would
    /// (CompileUnitParams::index).
    bool index = false;

    IndexRequest indexing;
};

/// One unit's compile: a single parse serving the products the frozen plan
/// names — the full index, a clang-tidy pass, or both.
struct CompileUnitParams {
    std::string file;
    std::string directory;
    /// See CompilationInput::project_root.
    std::string project_root;
    std::vector<std::string> arguments;
    /// Files on disk the command hides (Resolution::hidden).
    vfs::HiddenFiles hidden;

    /// PCM dependencies for TUs that import modules.
    std::unordered_map<std::string, std::string> pcms;

    /// The precompiled header the build declares for the command, built by
    /// clice; empty for none.
    std::string pch;

    /// Products of the run: the index, the errors the compile reports, the
    /// diagnostics an editor skipping header bodies misses, and a clang-tidy
    /// pass under this frozen configuration.
    bool index = false;
    bool errors = false;
    bool skipped_diagnostics = false;
    std::optional<tidy::TidyParams> tidy;

    IndexRequest indexing;
};

/// Code completion over unsaved buffer content.
struct CompletionParams {
    std::string file;
    std::string directory;
    std::vector<std::string> arguments;
    /// Files on disk the command hides (Resolution::hidden).
    vfs::HiddenFiles hidden;
    /// Files the command names that exist only in memory (path, content):
    /// a header context's synthesized fragments.
    SynthesizedFiles synthesized;

    /// The document's bytes (Session::source), and the place of the cursor
    /// in their text.
    std::string bytes;
    uint32_t offset = 0;
    std::pair<std::string, uint32_t> pch;
    std::unordered_map<std::string, std::string> pcms;

    /// The project's settings, carried whole — the worker holds no settings
    /// state and a change to them simply shows up on the next request.
    Settings settings;

    feature::CompletionClient client;

    /// What the edits' ranges count in: the client's position encoding.
    PositionEncoding encoding = PositionEncoding::UTF16;

    /// The names the index found for the typed prefix. When it found more
    /// of them, the list is incomplete: the editor asks again as the prefix
    /// grows.
    feature::CompileCompletion names;
};

/// A completion's reply: the list as the client takes it, and where the
/// `#include` goes that the items marked with their symbol need
/// (feature::Completion).
struct CompletionResult {
    codec::raw_value list{"null"};
    std::optional<feature::IncludePlace> include;
};

/// Signature help over unsaved buffer content; same inputs as completion.
struct SignatureHelpParams {
    std::string file;
    std::string directory;
    std::vector<std::string> arguments;
    /// Files on disk the command hides (Resolution::hidden).
    vfs::HiddenFiles hidden;
    /// Files the command names that exist only in memory (path, content):
    /// a header context's synthesized fragments.
    SynthesizedFiles synthesized;

    /// The document's bytes (Session::source), and the place of the cursor
    /// in their text.
    std::string bytes;
    uint32_t offset = 0;
    std::pair<std::string, uint32_t> pch;
    std::unordered_map<std::string, std::string> pcms;

    Settings settings;

    /// The label of the signature the client shows active, empty when the
    /// popup is not open.
    std::string selected;
};

/// Format a document (or a byte range of it) with clang-format.
struct FormatParams {
    std::string file;
    std::string text;
    LocalSourceRange range;  ///< Invalid range = full document.
};

/// The edits of the request's text, or why the file's style cannot be
/// read.
struct FormatResult {
    std::vector<TextReplacement> edits;
    std::string error;
};

/// A message where it is, located for CLI presentation: 1-based line and
/// column, the column counting bytes like the compiler's, and the byte
/// offset they name; a message no file holds (the command line's) has
/// none of them.
struct LocatedMessage {
    std::string file;
    std::uint32_t line = 0;
    std::uint32_t column = 0;
    std::uint32_t offset = 0;
    std::string message;

    auto operator<=>(const LocatedMessage&) const = default;
};

/// Result of a PCH or PCM build.
struct PrecompiledBuildResult {
    bool success = true;
    std::string error;
    /// On failure: whether `error` carries user-code compile errors. A failure
    /// without user errors indicates clice infrastructure breakage (anomaly).
    bool has_user_errors = false;

    /// The first of the user errors, where it is: the one a module's
    /// importers name as why it did not build.
    LocatedMessage first_error;

    /// How many errors the build met.
    std::uint32_t error_count = 0;

    /// The tmp path the PCH or PCM was written to.
    std::string output_path;

    /// Milliseconds since epoch, sampled before the build started. Files
    /// whose mtime is past this moment may differ from what the build read.
    std::int64_t started_at = 0;
    /// What the build read and looked for — on failure too: a build that
    /// failed on the user's errors fails again until one of them changes.
    std::vector<ReportedInput> deps;

    /// The TU index of the unit a PCM or a whole file's PCH build compiled
    /// (BuildPCMParams, BuildPCHParams::index).
    std::vector<std::byte> tu_index_data;

    /// See CompileUnitResult::index_in_file.
    bool index_in_file = false;
};

/// One of a unit's database entries.
struct UnitEntry {
    /// The unit's file.
    std::string file;

    /// The entry's place among the file's, from 1, as `clice command` lists
    /// them.
    std::uint32_t index = 0;
};

struct TidyDiagnostic {
    std::string file;
    std::uint32_t line = 0;
    std::uint32_t column = 0;

    /// Error (warning otherwise): the check is in WarningsAsErrors.
    bool error = false;

    /// The compiler's own error, which no header filter or lint set leaves
    /// out.
    bool compiler_error = false;

    std::string message;

    /// Check name, e.g. "bugprone-integer-division".
    std::string check;

    /// The notes clang-tidy attached ("previous definition is here").
    std::vector<LocatedMessage> notes;

    /// The entry whose command a lint run compiled the unit under, when it
    /// is not the first command of the unit's file (clice lint).
    protocol::optional<UnitEntry> entry;
};

struct CompileUnitResult {
    bool success = true;
    std::string error;

    /// The errors a completed run compiled with (plan product `errors`).
    std::vector<LocatedMessage> errors;

    /// Serialized TUIndex, merged by the master (plan product `index`).
    std::vector<std::byte> tu_index_data;

    /// The index went to IndexRequest::output_path instead of tu_index_data.
    bool index_in_file = false;

    /// Findings of the tidy pass (plan product `tidy`).
    std::vector<TidyDiagnostic> tidy_diagnostics;

    /// The diagnostics a compile skipping the function bodies of the
    /// headers can get wrong (feature::skipped_diagnostics) (plan product
    /// `skipped_diagnostics`).
    std::vector<feature::FileDiagnostic> skipped_diagnostics;

    /// The hash of the bytes skipped_diagnostics describe.
    std::uint64_t hash = 0;
};

/// Preprocess a unit for its include tree: where its compile enters each
/// file (see PreprocessedTree).
struct IncludeTreeParams {
    std::string file;
    std::string directory;
    /// See CompilationInput::project_root.
    std::string project_root;
    std::vector<std::string> arguments;
    /// Files on disk the command hides (Resolution::hidden).
    vfs::HiddenFiles hidden;
};

struct IncludeTreeResult {
    bool success = true;
    std::string error;

    /// The files the run read, the unit's own last, with the hash of the
    /// bytes it read of each.
    std::vector<std::string> paths;
    std::vector<std::uint64_t> content_hashes;

    /// The tree, each node's file an index into `paths`.
    std::vector<index::IncludeNode> nodes;

    /// Every file the run read or looked for: its includes, what its
    /// `__has_include` checks found, the places its failed lookups looked.
    std::vector<ReportedInput> deps;

    /// Milliseconds since epoch, sampled before the run started.
    std::int64_t started_at = 0;
};

/// Request the document links of an open file's AST. Only the focus file's
/// region is covered: the preamble is compiled into the PCH, and its links
/// live in the PCH's pch.idx index (spliced in by the master).
struct DocumentLinkParams {
    std::string path;
};

/// Request the folding ranges of an open file's AST. Unlike the links they
/// cover the preamble too: the folds of its directives come from a lexical
/// scan of the whole file, and a global module fragment's declarations are
/// read back from the PCH.
struct FoldingRangeParams {
    std::string path;
};

/// Request the code actions of an open file's AST on a byte range of its
/// text: fully computed against the worker's AST, index requests included
/// (see feature::CodeAction).
struct CodeActionParams {
    std::string path;
    LocalSourceRange range;

    /// The client's kind filter (feature::admits).
    std::vector<protocol::CodeActionKind> only;
};

/// Request the selection ranges of an open file's AST around byte offsets
/// of its text, one chain per offset (see feature::selection_ranges).
struct SelectionRangeParams {
    std::string path;
    std::vector<std::uint32_t> offsets;
};

/// Request the inlay hints of an open file's AST within a byte range of its
/// text (see feature::inlay_hints).
struct InlayHintParams {
    std::string path;
    LocalSourceRange range;

    /// The project's settings, carried whole — the worker holds no settings
    /// state and a change to them simply shows up on the next request.
    Settings settings;
};

/// Request the semantic tokens of an open file's AST (see
/// feature::semantic_tokens).
struct SemanticTokensParams {
    std::string path;

    /// The project's settings, carried whole — the worker holds no settings
    /// state and a change to them simply shows up on the next request.
    Settings settings;
};

/// Request the outline of an open file's AST (see feature::document_symbols).
struct DocumentSymbolParams {
    std::string path;

    /// The project's settings, carried whole — the worker holds no settings
    /// state and a change to them simply shows up on the next request.
    Settings settings;
};

/// Drop the document's AST: the master's pool decides which ASTs a worker
/// keeps.
struct EvictParams {
    std::string path;
};

/// Log into `<dir>/<the worker's name>.log` from now on, the lines kept
/// since the start first: the master learns where its session logs once a
/// project keeps its files on disk.
struct LogParams {
    std::string dir;
};

/// The id the request sent next to a stateful worker goes by in its start
/// report (StartedParams).
struct NextRequestParams {
    std::uint64_t id = 0;
};

/// A stateful worker began the work of a request, on a thread of its own:
/// the master times it from here, not from its send, as it may wait behind
/// the work of other documents.
struct StartedParams {
    std::uint64_t id = 0;
};

/// The most of its own memory a stateless worker held while its request
/// ran, sent right before the reply: the master samples it a second
/// apart, too seldom for a shorter request.
struct PeakParams {
    std::uint64_t memory = 0;
};

/// Whether a request builds — a compile, a PCH or PCM, an indexing run:
/// work whose time grows with the translation unit, where a query's never
/// should.
template <typename Params>
constexpr inline bool is_build =
    std::same_as<Params, CompileParams> || std::same_as<Params, BuildPCHParams> ||
    std::same_as<Params, BuildPCMParams> || std::same_as<Params, CompileUnitParams> ||
    std::same_as<Params, IncludeTreeParams>;

}  // namespace clice::worker

namespace kotatsu::ipc::protocol {

template <>
struct RequestTraits<clice::worker::CompileParams> {
    using Result = clice::worker::CompileResult;
    constexpr inline static std::string_view method = "clice/worker/compile";
};

template <>
struct RequestTraits<clice::worker::HoverParams> {
    using Result = std::optional<clice::feature::HoverInfo>;
    constexpr inline static std::string_view method = "clice/worker/hover";
};

template <>
struct RequestTraits<clice::worker::DocumentLinkParams> {
    using Result = std::vector<clice::feature::DocumentLink>;
    constexpr inline static std::string_view method = "clice/worker/documentLink";
};

template <>
struct RequestTraits<clice::worker::FoldingRangeParams> {
    /// Empty without an AST: the client then folds by its own means.
    using Result = std::optional<std::vector<clice::feature::FoldingRange>>;
    constexpr inline static std::string_view method = "clice/worker/foldingRange";
};

template <>
struct RequestTraits<clice::worker::CodeActionParams> {
    using Result = std::vector<clice::feature::CodeAction>;
    constexpr inline static std::string_view method = "clice/worker/codeAction";
};

template <>
struct RequestTraits<clice::worker::SelectionRangeParams> {
    /// Empty without an AST.
    using Result = std::vector<std::vector<clice::LocalSourceRange>>;
    constexpr inline static std::string_view method = "clice/worker/selectionRange";
};

template <>
struct RequestTraits<clice::worker::SemanticTokensParams> {
    /// Empty without an AST.
    using Result = std::optional<std::vector<clice::feature::SemanticToken>>;
    constexpr inline static std::string_view method = "clice/worker/semanticTokens";
};

template <>
struct RequestTraits<clice::worker::DocumentSymbolParams> {
    /// Empty without an AST.
    using Result = std::optional<std::vector<clice::feature::DocumentSymbol>>;
    constexpr inline static std::string_view method = "clice/worker/documentSymbol";
};

template <>
struct RequestTraits<clice::worker::InlayHintParams> {
    /// Empty without an AST.
    using Result = std::vector<clice::feature::InlayHint>;
    constexpr inline static std::string_view method = "clice/worker/inlayHint";
};

template <>
struct RequestTraits<clice::worker::BuildPCHParams> {
    using Result = clice::worker::PrecompiledBuildResult;
    constexpr inline static std::string_view method = "clice/worker/buildPch";
};

template <>
struct RequestTraits<clice::worker::BuildPCMParams> {
    using Result = clice::worker::PrecompiledBuildResult;
    constexpr inline static std::string_view method = "clice/worker/buildPcm";
};

template <>
struct RequestTraits<clice::worker::CompileUnitParams> {
    using Result = clice::worker::CompileUnitResult;
    constexpr inline static std::string_view method = "clice/worker/compileUnit";
};

template <>
struct RequestTraits<clice::worker::IncludeTreeParams> {
    using Result = clice::worker::IncludeTreeResult;
    constexpr inline static std::string_view method = "clice/worker/includeTree";
};

template <>
struct RequestTraits<clice::worker::CompletionParams> {
    using Result = clice::worker::CompletionResult;
    constexpr inline static std::string_view method = "clice/worker/completion";
};

template <>
struct RequestTraits<clice::worker::SignatureHelpParams> {
    using Result = codec::raw_value;
    constexpr inline static std::string_view method = "clice/worker/signatureHelp";
};

template <>
struct RequestTraits<clice::worker::FormatParams> {
    using Result = clice::worker::FormatResult;
    constexpr inline static std::string_view method = "clice/worker/format";
};

template <>
struct NotificationTraits<clice::worker::EvictParams> {
    constexpr inline static std::string_view method = "clice/worker/evict";
};

template <>
struct NotificationTraits<clice::worker::LogParams> {
    constexpr inline static std::string_view method = "clice/worker/log";
};

template <>
struct NotificationTraits<clice::worker::NextRequestParams> {
    constexpr inline static std::string_view method = "clice/worker/nextRequest";
};

template <>
struct NotificationTraits<clice::worker::StartedParams> {
    constexpr inline static std::string_view method = "clice/worker/started";
};

template <>
struct NotificationTraits<clice::worker::PeakParams> {
    constexpr inline static std::string_view method = "clice/worker/peak";
};

}  // namespace kotatsu::ipc::protocol
