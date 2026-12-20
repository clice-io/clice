module clice:worker.test_hooks;

import :support.prelude;
import :support.signal;
import :worker.protocol;

namespace clice::worker {

/// Park the work of the next request whose crash_tag is `tag` where it
/// starts, until released (see TestHooks::gate).
struct GateParams {
    std::uint64_t id = 0;
    std::string tag;
};

/// The gate parked a request's work.
struct GateParkedParams {
    std::uint64_t id = 0;
};

/// Let the work the gate parked go on, or drop the gate.
struct GateReleaseParams {
    std::uint64_t id = 0;
};

}  // namespace clice::worker

namespace clice {

/// The builds TestHooks counts and holds, named by the work they carry.
enum class BuildKind : std::uint8_t {
    Compile,
    PCH,
    PCM,
    Index,
};

/// The kinds' names in the protocol, by BuildKind.
constexpr inline std::array<llvm::StringLiteral, 4> build_kind_names = {
    "compile",
    "pch",
    "pcm",
    "index",
};

llvm::StringRef build_kind_name(BuildKind kind);

std::optional<BuildKind> parse_build_kind(llvm::StringRef name);

/// What the server's background loops do that a test waits for, as no
/// request of the test's starts it.
enum class LoopEvent : std::uint8_t {
    /// The database loop applied a change of a compilation database.
    DatabaseChange,
    /// The disk loop's looks found files changed.
    DiskChange,
    /// A checkpoint committed index shards.
    Checkpoint,
    /// The sources loop found a compiler that could not be asked answer.
    CompilersAnswered,
    /// A read-only server acquired the index writer lock and promoted to writer.
    WriterPromoted,
    /// A read-only server reloaded its read-only snapshot of the index database.
    SnapshotRefreshed,
};

/// The events' names in the protocol, by LoopEvent.
constexpr inline std::array<llvm::StringLiteral, 6> loop_event_names = {
    "databaseChange",
    "diskChange",
    "checkpoint",
    "compilersAnswered",
    "writerPromoted",
    "snapshotRefreshed",
};

std::optional<LoopEvent> parse_loop_event(llvm::StringRef name);

/// The master's test hooks, fed by the worker pool only while
/// CLICE_TEST_HOOKS=1 (WorkerPool::hooks): how many builds of each
/// kind a worker ran per file; holds that park a build's reply between its
/// arrival and its delivery; gates that park a request's work in its worker
/// where it starts; and watches announcing what the background loops did,
/// which park nothing. Parked, a build is still in flight to the master —
/// its attempt has not finished, the requests waiting on it wait on — though
/// its worker is free again: a test acts while the master waits for a
/// build, without making one slow.
class TestHooks {
public:
    /// Send a request to the worker behind `peer`; the gate waiting for a
    /// request of its tag, if any, goes ahead of it.
    template <typename Params>
    ipc::RequestResult<Params> send(const std::shared_ptr<ipc::BincodePeer>& peer,
                                    const Params& params,
                                    ipc::request_options opts);

    /// A request ended with `result`, its worker free again: a build a
    /// worker ran to its end is counted, and its reply parked while a hold
    /// takes it. A build the master withdrew comes back cancelled whatever
    /// the worker had done, or as a compile the worker stopped; one no
    /// worker took, unavailable.
    template <typename Params, typename Result>
    async::task<> replied(const Params& params, const Result& result);

    /// A worker ran a build of `kind` for `file` and its reply arrived:
    /// counts the build, then parks the reply while a hold takes it. A
    /// hold takes one reply, the first to arrive after it was placed.
    async::task<> returned(BuildKind kind, llvm::StringRef file);

    /// Hold the next reply of `kind` for `file`, whenever it comes; returns
    /// the hold's id.
    std::uint64_t hold(BuildKind kind, std::string file);

    /// Gate the next request whose crash tag (worker::crash_tag) is `tag`:
    /// its work parks in the worker where it starts (see run_test_hooks),
    /// the worker busy with it. Returns the gate's id, drawn with the
    /// holds'.
    std::uint64_t gate(std::string tag);

    /// A request of `tag` is about to go to the worker behind `peer`: the
    /// gate waiting for one, if any, goes ahead of it; returns its id.
    std::optional<std::uint64_t> sending(llvm::StringRef tag,
                                         const std::shared_ptr<ipc::BincodePeer>& peer);

    /// The request the gate went ahead of came back. A gate whose work it
    /// never reached — the request withdrawn first, or finding nothing to
    /// do — is dropped, in the worker too: left standing there, it would
    /// park the next request of its tag.
    void answered(std::uint64_t id);

    /// The worker parked the work of a gated request.
    void gate_parked(std::uint64_t id);

    /// Let the reply the hold parked, or the work the gate parked, go on;
    /// or drop a hold or gate nothing reached yet. False when none has the
    /// id.
    bool release(std::uint64_t id);

    /// Release every hold and gate: a stopping server parks nothing.
    void release_all();

    /// Watch for the next `event`; on_held announces it under the returned
    /// id, drawn with the holds'.
    std::uint64_t watch(LoopEvent event);

    /// A background loop did `event`: every watch for it is announced and
    /// dropped.
    void happened(LoopEvent event);

    struct Hold {
        std::uint64_t id;
        BuildKind kind;
        std::string file;

        /// A reply is parked on the hold.
        bool parked = false;

        /// Set by the release; the parked reply waits on it.
        std::shared_ptr<async::event> released = std::make_shared<async::event>();
    };

    struct Gate {
        std::uint64_t id;
        std::string tag;

        /// The gated request went to a worker, the one behind `worker`.
        bool sent = false;
        std::weak_ptr<ipc::BincodePeer> worker;

        /// The worker parked the request's work.
        bool parked = false;
    };

    /// The holds placed and not released, in placement order.
    llvm::ArrayRef<Hold> holds() const {
        return placed;
    }

    /// The gates placed and not released, in placement order.
    llvm::ArrayRef<Gate> gates() const {
        return standing;
    }

    /// Builds a worker ran to their end — answered, or died running — per
    /// file, indexed by BuildKind. One the master withdrew (preempted,
    /// outdated) is not counted and passes every hold.
    llvm::StringMap<std::array<std::uint32_t, build_kind_names.size()>> builds;

    /// A hold parked a reply, a gate a request's work, or a watch saw its
    /// event; carries its id.
    Signal<std::uint64_t> on_held;

private:
    struct Watch {
        std::uint64_t id;
        LoopEvent event;
    };

    std::uint64_t take_id();

private:
    std::vector<Hold> placed;

    std::vector<Gate> standing;

    std::vector<Watch> watches;

    /// The workers a gate went to, whose parks gate_parked hears of.
    std::vector<std::weak_ptr<ipc::BincodePeer>> heard;

    std::uint64_t next_id = 1;
};

template <typename Params>
ipc::RequestResult<Params> TestHooks::send(const std::shared_ptr<ipc::BincodePeer>& peer,
                                           const Params& params,
                                           ipc::request_options opts) {
    auto gate = sending(worker::crash_tag(params), peer);
    auto result = co_await peer->send_request(params, std::move(opts));
    if(gate) {
        answered(*gate);
    }
    co_return std::move(result);
}

template <typename Params, typename Result>
async::task<> TestHooks::replied(const Params& params, const Result& result) {
    // Withdrawn, or never sent: no worker found to take it.
    if(!result.has_value() && (result.error().code == worker::dispatch_errc::cancelled ||
                               result.error().code == worker::dispatch_errc::worker_unavailable ||
                               result.error().code == worker::dispatch_errc::insufficient_memory)) {
        co_return;
    }
    if constexpr(std::same_as<Params, worker::CompileParams>) {
        if(!result.has_value() || result->status != worker::CompileStatus::Cancelled) {
            co_await returned(BuildKind::Compile, params.path);
        }
    } else if constexpr(std::same_as<Params, worker::BuildPCHParams>) {
        co_await returned(BuildKind::PCH, params.file);
    } else if constexpr(std::same_as<Params, worker::BuildPCMParams>) {
        co_await returned(BuildKind::PCM, params.file);
    } else if constexpr(std::same_as<Params, worker::CompileUnitParams>) {
        co_await returned(BuildKind::Index, params.file);
    }
}

/// The worker's side of the gates: the master names a request by its crash
/// tag right before it sends the request (TestHooks::gate); the work of the
/// first request of that tag to start parks where it starts, on the thread
/// that runs it, until the master releases the gate. The worker is then
/// busy with the request as with real work, so a cancel, an edit or a
/// death arrives while the work is under way.
void install_test_hooks(ipc::BincodePeer& peer, async::event_loop& loop);

/// The test hooks of a request whose work starts on the calling thread (see
/// CrashScope): a gate standing for `tag` parks it; the environment can
/// delay it (CLICE_TEST_JITTER), crash its worker in it
/// (CLICE_TEST_CRASH_REQUEST, as CLICE_TEST_CRASH_KIND says) or kill its
/// worker as from outside (CLICE_TEST_KILL_REQUEST).
void run_test_hooks(llvm::StringRef tag);

}  // namespace clice

namespace kotatsu::ipc::protocol {

template <>
struct NotificationTraits<clice::worker::GateParams> {
    constexpr inline static std::string_view method = "clice/worker/gate";
};

template <>
struct NotificationTraits<clice::worker::GateParkedParams> {
    constexpr inline static std::string_view method = "clice/worker/gateParked";
};

template <>
struct NotificationTraits<clice::worker::GateReleaseParams> {
    constexpr inline static std::string_view method = "clice/worker/gateRelease";
};

}  // namespace kotatsu::ipc::protocol
