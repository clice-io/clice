/// The control channel of a serving writer: what the commands that find
/// the index writer lock taken by a server ask of it, and the server's side
/// answering. Paths are absolute filesystem paths.

module clice:server.control;

import :index.database.writer_lock;
import :support.prelude;

namespace clice {

class ServedProject;

}  // namespace clice

namespace clice::control {

/// Run a pass over the build — every unit re-validated against the disk, the ones
/// the hash gate finds current skipped — and answer once the index is
/// persisted. Refused when `configuration` is not the one the server
/// indexes.
struct IndexParams {
    std::string configuration;
};

struct IndexResult {
    /// Units whose index is not current after the pass: the attempt
    /// failed for good, or an open document's compile serves it.
    std::vector<std::string> failed;
};

/// Pause the server's background index, cancelling any in-flight pass and
/// answering once the background index is idle. When `lease` is true, holds a
/// reference-counted idle lease for the lifetime of this connection instead of
/// flipping manual pause.
struct PauseParams {
    bool lease = false;
};

struct PauseResult {};

/// Clear manual pause on the server's background index.
struct ResumeParams {};

struct ResumeResult {};

/// What a server answers first, within a bound: that it serves at all.
struct StatusParams {};

struct StatusResult {};

/// Why a request to the serving writer failed.
struct AskError {
    std::string message;

    /// The server did not answer within the bound — hung, or stopped — so
    /// the asker may go on without it.
    bool unanswered = false;
};

/// Ask the serving writer at `endpoint` to run a pass over the build and
/// wait for the index to be persisted. Runs to completion on an event loop of its
/// own; a refused connection, a server that does not answer its status
/// within the bound (`CLICE_TEST_CONTROL_WAIT_MS` for the tests), or one
/// that goes away mid-request is the error.
std::expected<IndexResult, AskError> request_index(const index::ServerEndpoint& endpoint,
                                                   llvm::StringRef configuration);

/// Ask the serving writer at `endpoint` to pause background indexing and wait
/// until its background index is idle.
std::expected<void, AskError> request_pause(const index::ServerEndpoint& endpoint);

/// Ask the serving writer at `endpoint` to resume background indexing.
std::expected<void, AskError> request_resume(const index::ServerEndpoint& endpoint);

/// Hold an idle lease on `endpoint` (when present and reachable) while running
/// `command` with inherited stdio, forwarding termination signals and
/// returning the child's exit code. If no server is running or the server
/// cannot be reached within the bound, runs `command` directly.
int run_with_lease(const std::optional<index::ServerEndpoint>& endpoint,
                   llvm::ArrayRef<std::string> command);

/// Where a project's control channel listens.
struct Listener {
    async::pipe::acceptor acceptor;

    /// The socket's path, a named pipe's name on Windows.
    std::string name;
};

/// Listen for the control channel of the project whose cache directory is
/// `cache_dir`, which only its user can connect to: a socket in the cache
/// directory, a named pipe on Windows.
std::expected<Listener, std::string> listen(llvm::StringRef cache_dir, async::event_loop& loop);

/// Serve a project's control channel: accept connections on `acceptor`
/// for as long as the task runs, each answering the control requests
/// against the project.
async::task<> serve(ServedProject& project, async::pipe::acceptor acceptor);

}  // namespace clice::control

namespace kotatsu::ipc::protocol {

template <>
struct RequestTraits<clice::control::StatusParams> {
    using Result = clice::control::StatusResult;
    constexpr inline static std::string_view method = "clice/status";
};

template <>
struct RequestTraits<clice::control::IndexParams> {
    using Result = clice::control::IndexResult;
    constexpr inline static std::string_view method = "clice/index";
};

template <>
struct RequestTraits<clice::control::PauseParams> {
    using Result = clice::control::PauseResult;
    constexpr inline static std::string_view method = "clice/pause";
};

template <>
struct RequestTraits<clice::control::ResumeParams> {
    using Result = clice::control::ResumeResult;
    constexpr inline static std::string_view method = "clice/resume";
};

}  // namespace kotatsu::ipc::protocol
