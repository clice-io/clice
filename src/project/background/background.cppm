module clice:project.background;

import :feature.diagnostics;
import :support.prelude;
import :support.signal;
import :vfs.ids;
import :worker.protocol;

namespace clice {

struct Project;

namespace testing {

struct IndexerFixture;

}

/// Policy for a queued or dispatched background reindex. Query freshness is
/// decided independently by FreshnessGate on content hashes, not by this enum.
enum class ReindexKind : std::uint8_t {
    /// Verify freshness and compile only if the index does not already hold
    /// current data (or if skipped-body diagnostics were requested). Does not
    /// outdate an in-flight dispatch or reset the lost-run retry budget.
    Check,
    /// Supersede an in-flight compile under the old command. The command
    /// may change back before dispatch, so still check the manifest then.
    Command,
    /// Compile even if the manifest holds, e.g. to restore a discarded
    /// variant or pick up a different module provider.
    Rebuild,
};

/// The background index's queue of the files owed a reindex: the order they
/// are indexed in, the pending work not yet dispatched, and the immutable
/// snapshot of any currently dispatched attempt.
///
/// Invariants:
/// - Every live entry has `pending`, `dispatched`, or both.
/// - `pending` holds only work not yet taken; `dispatched` is immutable once
///   taken and never modified by later recordings.
/// - Every external `record()` allocates a globally increasing sequence.
///   Both `Command` and `Rebuild` advance `content_seq` and reset the retry budget.
/// - Restoring a failed dispatch merges its `Work` into `pending` with a fresh
///   sequence while preserving `content_seq` and the retry budget.
/// - Physical positions in `order` are deduplicated by `queued_files` so a
///   cleared-and-rerecorded file reuses its existing slot; `end_pass()` and
///   `begin_pass()` compact consumed prefixes and cleared tombstones.
class ReindexQueue {
public:
    struct Work {
        ReindexKind kind = ReindexKind::Check;
        bool diagnostics = false;

        void merge(Work other) {
            kind = std::max(kind, other.kind);
            diagnostics = diagnostics || other.diagnostics;
        }
    };

    struct TakenReindex {
        Fid id;
        std::uint64_t seq = 0;
        Work work{};
    };

    /// Why a dispatch failed.
    enum class Failure : std::uint8_t {
        /// The run killed its worker (the worker named it): the same
        /// bytes would again, so the file waits for a change.
        Crashed,
        /// The worker died under it for some other reason — a death that
        /// named nothing, another request's crash: requeue on the budget.
        Lost,
        /// Preempted, or an outage the pool revives from: says nothing
        /// about the file, requeue freely.
        Preempted,
    };

    /// What a failed dispatch did to the file's pending state.
    enum class FailureDecision : std::uint8_t {
        /// The dispatch no longer matches the entry (file removed or recreated
        /// mid-flight); nothing on the current entry was touched.
        Dropped,
        /// A command change or rebuild overtook the dispatch. The pending
        /// work and fresh budget survive untouched.
        Outdated,
        /// The file's run crashed, or its requeue budget is spent; the
        /// entry (including same-generation Check follow-ups) is abandoned.
        GaveUp,
        /// The dispatched work merged back into `pending` for the next pass.
        Requeued,
    };

    struct FailureResult {
        FailureDecision decision;
        /// Sequence cutoff for waking attempt waiters: `taken.seq` normally, or
        /// the removed entry's `latest_seq` on `GaveUp` so discarded follow-up
        /// waiters wake too without touching work booked afterwards.
        std::uint64_t wake_through = 0;
    };

    /// Outcome of finishing a non-failing dispatch.
    enum class FinishOutcome : std::uint8_t {
        /// Dispatch no longer matches the entry (cleared or recreated).
        Dropped,
        /// Dispatch matched and was released, but newer pending work remains.
        Superseded,
        /// Dispatch matched and retired the entry completely.
        Finished,
    };

    explicit ReindexQueue(unsigned max_requeues) : max_requeues(max_requeues) {}

    /// Record (or merge into) pending work for `id`, queueing a physical slot
    /// unless `id` already holds an unconsumed one. Leaves any in-flight
    /// `dispatched` snapshot untouched.
    void record(Fid id, Work work);

    void record(Fid id, ReindexKind kind, bool diagnostics = false) {
        record(id, Work{.kind = kind, .diagnostics = diagnostics});
    }

    /// Move the places of `files` to the front of the places not taken yet,
    /// in the order `files` lists them. A place past the running pass stays
    /// past it and leads the next pass: the pass may have the file in
    /// flight, and a second attempt there would join the same node, where
    /// only one of the two commits a result.
    void move_to_front(llvm::ArrayRef<Fid> files);

    /// Start a pass over every live pending file queued now — those moved to
    /// the front first, then those `first` picks, then the others; returns the
    /// exact count of live places in the pass. Anything queued during the
    /// pass — its own failures' requeues included — waits for the next
    /// one: consuming a requeue in the pass that produced it is what let a
    /// worker outage spin the dispatch loop against instant failures (#611).
    std::size_t begin_pass(llvm::function_ref<bool(Fid)> first);

    /// Whether the running pass has places not taken yet.
    bool pass_left() const {
        return position < pass_end;
    }

    /// Take the next live place of the running pass, moving its `pending`
    /// work into `dispatched` and returning a copy. Tombstone places whose
    /// entry was cleared are skipped.
    std::optional<TakenReindex> take_next();

    /// End the running pass, compacting consumed prefixes and cleared
    /// tombstones while keeping unconsumed next-pass places intact.
    void end_pass();

    /// Number of live files with pending (not yet dispatched) work. O(1).
    std::size_t queued() const {
        return pending_count;
    }

    /// Whether `id` currently has live pending (not yet dispatched) work.
    bool queued(Fid id) const {
        auto it = entries.find(id);
        return it != entries.end() && it->second.pending.has_value();
    }

    /// Latest sequence number recorded for `id` (pending or in flight), for
    /// waiters binding to the current attempt.
    std::optional<std::uint64_t> latest_seq(Fid id) const {
        auto it = entries.find(id);
        if(it == entries.end()) {
            return std::nullopt;
        }
        return it->second.latest_seq;
    }

    /// The current entry's active dispatch, even if newer pending work is
    /// also queued behind it; nullopt when nothing is dispatched for the
    /// current entry.
    std::optional<TakenReindex> in_flight(Fid id) const {
        auto it = entries.find(id);
        return it != entries.end() ? it->second.dispatched : std::nullopt;
    }

    /// Finish a non-failing dispatch if it still matches `entry.dispatched`.
    /// When `preserve_diagnostics` is set and newer pending work remains,
    /// carry the diagnostics requirement forward onto `entry.pending` so a
    /// plain `Check` successor cannot skip via `index_holds()` and lose them.
    FinishOutcome finish(const TakenReindex& taken, bool preserve_diagnostics = false);

    /// True if `taken` no longer names the entry's active dispatch (cleared or
    /// recreated) or a command change or rebuild overtook it. A `Check`
    /// recording does NOT outdate an in-flight dispatch.
    bool outdated(const TakenReindex& taken) const;

    /// Consume a failed dispatch if it still matches `entry.dispatched`: drop
    /// if mismatched, keep newer work on `Outdated`, abandon on `Crashed` or
    /// exhausted `Lost` budget, or merge `taken.work` back into `pending`
    /// without advancing `content_seq` or resetting `requeues`.
    FailureResult on_dispatch_failure(const TakenReindex& taken, Failure failure);

    bool contains(Fid id) const {
        return entries.contains(id);
    }

    /// Forget a file's entry (file removed from disk), invalidating its
    /// dispatch identity so any unwinding old attempt is dropped. An
    /// unconsumed physical position in `order` stays as a tombstone until
    /// reused or compacted so a recreate never appends a duplicate place.
    void clear(Fid id);

private:
    friend struct testing::IndexerFixture;

    struct Entry {
        std::optional<Work> pending;
        std::optional<TakenReindex> dispatched;

        std::uint64_t latest_seq = 0;

        /// Sequence number of the newest command change or rebuild.
        /// `outdated()` compares against this, not `latest_seq`: a `Check`
        /// recording or retry bumps `latest_seq` without discarding an
        /// in-flight run.
        std::uint64_t content_seq = 0;

        /// Lost-run requeues of this entry. Bounds the damage of a file whose
        /// runs keep dying without the worker naming it (e.g. an OOM kill).
        unsigned requeues = 0;
    };

    void compact_order();

    llvm::DenseMap<Fid, Entry> entries;

    /// Physical queue of files; indices `< position` are consumed.
    std::vector<Fid> order;

    std::size_t position = 0;

    /// End of the running pass's slice in `order`; equals `position` when idle.
    std::size_t pass_end = 0;

    /// Files currently holding an unconsumed physical position in `order`
    /// (may include cleared tombstones until compacted or skipped).
    llvm::DenseSet<Fid> queued_files;

    /// Subset of `queued_files` promoted by `move_to_front`, kept ahead of
    /// `begin_pass`'s `first` predicate.
    llvm::DenseSet<Fid> moved_files;

    /// Exact count of entries with `pending.has_value()`.
    std::size_t pending_count = 0;

    std::uint64_t seq = 0;

    unsigned max_requeues;
};

/// How a background index's passes run (BackgroundIndex::start).
struct BackgroundOptions {
    /// Every attempt brings back the errors its compile reported, for
    /// last_attempts: the one-shot `clice index` lists them.
    bool errors = false;

    /// Every attempt of a unit with a database entry brings back the
    /// diagnostics a compile skipping the bodies of the headers it
    /// includes can get wrong (skipped_diagnostics): the editor's, which
    /// skips them, shows them.
    bool skipped_diagnostics = false;
};

/// The background index of a project: the passes that drive its units
/// through their compiles (Project::compile_unit) to drain the queue of owed
/// reindexes, batched by an idle delay and fed to the workers within a
/// window — and nothing about what a run produces or where results live
/// (the project's index). Reindexes are booked whether it runs or not;
/// passes run once its owner starts it: a server that indexes when its
/// project opened, `clice index` at once, `clice lint --index` after its
/// own pass.
class BackgroundIndex {
public:
    explicit BackgroundIndex(Project& project) : project(project) {}

    /// Progress of the current (or last) indexing pass. The reporter reads
    /// it on each on_progress_changed emission — the signal only wakes it.
    struct Progress {
        enum class Stage : std::uint8_t { Begin, Report, End };

        Stage stage = Stage::Begin;

        std::size_t total = 0;

        /// The pass's units finished: indexed, skipped as fresh, failed,
        /// or refused by the graph.
        std::size_t completed = 0;

        /// The pass's units it indexed.
        std::size_t indexed = 0;

        /// The pass's units that failed to index (LastAttempt::failed).
        std::size_t failed = 0;
    };

    /// A run's skipped-body diagnostics of a file, of the bytes hashing to
    /// `hash`.
    struct SkippedDiagnostics {
        std::uint64_t hash = 0;

        std::vector<feature::FileDiagnostic> diagnostics;
    };

    /// What a file's latest attempt left when it did not index clean: an
    /// index with the errors its compile reported, or a failure for good —
    /// rejected by the worker, an empty or unverifiable result, a spent
    /// crash budget, or a dead IPC path — for want of memory or not. A
    /// later attempt that indexes clean removes it again. The one-shot
    /// `clice index` reports a partial build from these.
    struct LastAttempt {
        bool failed = false;

        /// A failure for want of memory alone: what its worker reached.
        std::optional<std::uint64_t> too_big;

        /// The errors an indexed compile reported (start's `errors`).
        std::vector<worker::LocatedMessage> errors;
    };

    /// Passes run from now on, as `options` say: what was booked so far,
    /// and what the index owes — every member it holds nothing of and every
    /// unit outdated (ProjectIndex::mark_outdated) as `Check`, and the units
    /// owed variants a rebuild discarded as `Rebuild`.
    void start(BackgroundOptions options = {});

    /// Passes run: started and not stopped.
    bool started() const {
        return state == State::Started;
    }

    /// Cancel background indexing and wait for all its tasks to finish; no
    /// pass starts again.
    async::task<> stop();

    /// Book a reindex of the file. A file booked twice keeps a single queue
    /// entry. The strongest kind wins and `diagnostics` combines with OR.
    /// False for a file the build does not compile as a unit, or one a rule
    /// keeps out of the index: nothing is booked and no attempt will ever
    /// finish.
    bool enqueue(Fid file, ReindexKind kind, bool diagnostics = false);

    /// Someone is reading the file through the index and nothing serves it
    /// yet, or its skipped-body diagnostics (`diagnostics`): book it at the
    /// front of the queue and start a pass without the idle delay. A running
    /// pass finishes undisturbed; the file then leads the next one. A file
    /// the background index refuses finishes its attempt at once
    /// (on_attempt_finished): none will ever run.
    void index_first(Fid file, bool diagnostics = false);

    /// The user opened the file: of what reading it needs from the index,
    /// at most related_limit units still queued lead the queue, and a pass
    /// starts without the idle delay — the file itself, its counterparts
    /// best first, then the units including it, one include level after
    /// another. Within a level the nearest in the directory tree lead, and
    /// of those below the same directory, the ones in directories named as
    /// the file's: `lib/Sema/` reading `include/clang/Sema/Sema.h` before
    /// `examples/` reading it. A later call's units lead an earlier one's.
    void index_related_first(Fid file);

    /// The last run's skipped-body diagnostics of the file; null for none,
    /// or once a reindex booked for a change of its inputs dropped them.
    const SkippedDiagnostics* skipped_diagnostics(Fid file) const {
        auto it = skipped.find(file);
        return it != skipped.end() ? &it->second : nullptr;
    }

    /// Whether an in-flight dispatch of `file` will collect its skipped-body
    /// diagnostics under the current options and build policy.
    bool collecting_skipped_diagnostics(Fid file) const;

    /// The inputs of the file's skipped-body diagnostics changed.
    void forget_skipped_diagnostics(Fid file) {
        skipped.erase(file);
    }

    /// Forget a file's pending reindex (e.g. file removed from disk) and wake
    /// its attempt waiters.
    void forget(Fid file);

    /// The reindexes booked and not finished.
    const ReindexQueue& queue() const {
        return reindexes;
    }

    /// Schedule a pass (respects the idle delay and dedup). `immediate`
    /// skips the idle batching window — used by the pass tail for work
    /// requeued during the pass that just ended, and by index_first, which
    /// re-arms an already-armed timer to fire now (waiting out a previously
    /// scheduled idle window would starve the reader). Nothing before
    /// start(): what is booked waits for it.
    void schedule(bool immediate = false);

    /// No pass runs, and none is owed: nothing is scheduled or running, and
    /// either nothing is queued or passes cannot run now (stopped, off, or
    /// paused/leased without an active drain).
    bool idle() const {
        return !running() && !scheduled() && (reindexes.queued() == 0 || !pass_allowed());
    }

    /// Wait until idle(): every allowed pass, requeue passes included, has run
    /// and saved its results (or an aborted pass has unwound and saved).
    async::task<> wait_idle();

    /// Wait until an explicit drain started at `generation` reaches idle, or
    /// returns false immediately if interrupted (pause, lease, or stop).
    async::task<bool> wait_drain(std::uint64_t generation);

    /// Wait until the pending (re)index attempt observed at call time finishes
    /// — the merge committed, the attempt gave up, or the entry was cleared —
    /// and return immediately when nothing is pending or passes are disallowed.
    /// One attempt, not an idle file: a requeue arriving during the flight does
    /// not extend the wait. For replies clients cache with no refresh request
    /// (outline, links): answered while the didOpen index_first is still
    /// running, the empty result would freeze until the next edit.
    async::task<> await_attempt(Fid file);

    /// Temporarily pause dispatching new background tasks to give priority to
    /// user requests. Indexing tasks already dispatched to workers continue,
    /// and no new tasks are sent until resume() is called. Nested pairs work.
    void pause();

    void resume();

    /// Manual pause (from `[workers] indexing = "manual"`, LSP, or CLI).
    /// Setting it true immediately cancels any running pass (including a
    /// drain pass) so in-flight units are preempted back into the queue,
    /// completed work is saved, and CPU is released. Clearing it resumes
    /// automatic passes when no lease is held.
    void set_manual_pause(bool paused);

    bool manual_paused() const {
        return mode != Mode::Automatic;
    }

    /// RAII hold on a control-channel idle lease; a moved-from one holds
    /// nothing. While any lease is held, background indexing stays paused and
    /// no pass (automatic or drain) may run.
    struct [[nodiscard]] Lease {
        BackgroundIndex* background = nullptr;

        Lease() = default;

        explicit Lease(BackgroundIndex& background) : background(&background) {}

        Lease(Lease&& other) noexcept : background(std::exchange(other.background, nullptr)) {}

        Lease& operator=(Lease&& other) noexcept {
            if(this != &other) {
                if(background) {
                    background->release_lease();
                }
                background = std::exchange(other.background, nullptr);
            }
            return *this;
        }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        ~Lease() {
            if(background) {
                background->release_lease();
            }
        }
    };

    /// Acquire a reference-counted idle lease: cancels any active or scheduled
    /// pass (automatic or drain) and prevents new passes until the returned
    /// Lease is destroyed.
    Lease acquire_lease();

    std::size_t lease_count() const {
        return leases;
    }

    /// Externally paused: manual pause or at least one active lease.
    bool hard_paused() const {
        return manual_paused() || leases > 0;
    }

    /// Whether a background indexing pass is currently allowed to run.
    bool pass_allowed() const {
        return started() && leases == 0 && mode != Mode::Paused;
    }

    /// Whether a background indexing pass (including its save/finalization) is
    /// currently running.
    bool running() const {
        return current_pass != nullptr;
    }

    /// Whether a pass is waiting on its idle timer.
    bool scheduled() const {
        return idle_timer != nullptr;
    }

    /// Start a one-off indexing drain that runs through follow-up work and
    /// persistence, then leaves manual pause intact. Returns false if not
    /// started or a lease is currently held.
    bool start_one_off();

    /// Interruption sequence incremented whenever pause, lease acquisition, or
    /// stop establishes an interruption boundary — lets callers distinguish a
    /// completed drain from an interrupted one.
    std::uint64_t pause_generation() const {
        return pause_gen;
    }

    /// Emitted when manual pause, lease count, or pass eligibility changes.
    Signal<> on_pause_changed;

    /// Pause once `units` more files are dispatched, so exactly that many
    /// finish before the pause holds (CLICE_TEST_PAUSE).
    void pause_after(std::size_t units) {
        dispatches_before_pause = units;
    }

    const Progress& progress() const {
        return current;
    }

    /// Emitted whenever the indexing progress changes (pass begins, a file
    /// completes, pass ends).
    Signal<> on_progress_changed;

    /// Emitted when an index attempt of the file finished with no retry
    /// pending, or the file was refused (index_first), before the attempt's
    /// waiters wake (contract 5): an open document waiting on the index
    /// re-derives its route against what its owner made of the result.
    Signal<Fid> on_attempt_finished;

    /// The files whose latest attempt did not index clean.
    const llvm::DenseMap<Fid, LastAttempt>& last_attempts() const {
        return attempts;
    }

    /// Whether the file's latest attempt failed for good.
    bool failed(Fid file) const {
        auto it = attempts.find(file);
        return it != attempts.end() && it->second.failed;
    }

    /// TUs actually indexed and merged this session — dispatches the
    /// freshness gate skipped do not count. The one-shot `clice index`
    /// reports its work from this, so a warm rerun honestly says 0.
    std::size_t indexed() const {
        return indexed_units;
    }

private:
    friend struct testing::IndexerFixture;

    struct PassState;

    /// One pass, once the idle delay schedule() armed has passed: index the
    /// files queued when it starts, save, and schedule the next pass for
    /// what it queued.
    async::task<> run_pass(std::shared_ptr<async::timer> timer = nullptr);

    async::task<> feed(async::task_group<>& workers,
                       PassState& pass,
                       std::size_t total,
                       std::size_t& dispatched);

    async::task<> run(ReindexQueue::TakenReindex taken,
                      std::size_t index,
                      std::size_t total,
                      PassState& pass);

    /// Stop and detach any pending idle timer so a paused-then-resumed pass
    /// never races the cancelled timer's coroutine.
    void cancel_scheduled();

    /// Cancel any scheduled or active pass and wake parked attempt/drain waiters.
    void abort_pass();

    void release_lease();

    /// Wake every parked await_attempt waiter across all files.
    void wake_all_waiters();

    /// Wake the file's waiters whose observed sequence number the finished
    /// attempt covers (`seq` and older) and drop their events. The default
    /// wakes every waiter — for the paths where no further attempt will come
    /// (entry cleared, shutdown).
    void wake_waiters(Fid file, std::uint64_t seq = -1);

    void record(Fid file, LastAttempt attempt);

private:
    constexpr static unsigned max_requeues = 3;

    /// Past the nearest units of a header thousands of units include,
    /// moving more of them ahead only reorders the backlog, and pushes back
    /// the files opened before it.
    constexpr static std::size_t related_limit = 16;

    Project& project;

    enum class State : std::uint8_t { Off, Started, Stopped };

    enum class Mode : std::uint8_t { Automatic, Paused, Drain };

    State state = State::Off;

    Mode mode = Mode::Automatic;

    BackgroundOptions options;

    /// The pending and in-flight reindexes and their order.
    /// `run()` is the single decision point for skipping via `index_holds()`;
    /// duplicating it in `feed()` would reintroduce policy-blind skips.
    ReindexQueue reindexes{max_requeues};

    Progress current;

    llvm::DenseMap<Fid, LastAttempt> attempts;

    /// The last skipped-body diagnostics of every file, open or not.
    llvm::DenseMap<Fid, SkippedDiagnostics> skipped;

    std::size_t indexed_units = 0;

    struct AttemptWait {
        std::uint64_t seq;

        std::shared_ptr<async::event> event;
    };

    /// The events await_attempt waiters park on, per file and per pending
    /// sequence number observed at wait time; each fires when an attempt
    /// covering it finishes (or wholesale at stop). Keyed by it so a
    /// requeue during an attempt's flight cannot extend earlier waits — the
    /// wait promises one attempt, not an idle file.
    llvm::DenseMap<Fid, llvm::SmallVector<AttemptWait, 2>> attempt_waits;

    /// Set whenever a pass ends, is aborted, or stops; wait_idle() and
    /// wait_drain() wait on it.
    async::event pass_ended{false};

    std::shared_ptr<async::timer> idle_timer;

    /// When soft-paused, new index tasks wait on this event. A counter, so
    /// nested pause/resume pairs work.
    std::size_t pause_depth = 0;

    async::event resume_event{true};

    /// Active control-channel idle lease count.
    std::size_t leases = 0;

    /// Interruption sequence incremented on every abort_pass() / stop().
    std::uint64_t pause_gen = 0;

    /// Live pass state while `run_pass()` is executing (through save and
    /// finalization).
    PassState* current_pass = nullptr;

    /// Dispatches left before pause_after() pauses; zero when none is due.
    std::size_t dispatches_before_pause = 0;

    async::task_group<> tasks;
};

/// Pauses indexing for its lifetime; a moved-from one holds nothing.
struct [[nodiscard]] ScopedPause {
    BackgroundIndex* background;

    explicit ScopedPause(BackgroundIndex& background) : background(&background) {
        background.pause();
    }

    ScopedPause(ScopedPause&& other) noexcept :
        background(std::exchange(other.background, nullptr)) {}

    ScopedPause& operator=(ScopedPause&&) = delete;

    ~ScopedPause() {
        if(background) {
            background->resume();
        }
    }
};

}  // namespace clice
