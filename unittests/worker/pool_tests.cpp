module;

#ifndef _WIN32
#include <signal.h>
#endif

module clice;

import :support.logging;
import :support.signal;
import :unittests.utils.anomaly_capture;
import :unittests.utils;
import :unittests.worker.helpers;
import :worker.pool;
import :worker.protocol;
import :worker.scheduler;
import :worker.test_hooks;

namespace clice::testing {

namespace {

/// The link of a slot the fixture adds, which no process is behind: what
/// is written to it goes nowhere, and the fixture never reads it.
struct NullTransport : ipc::Transport {
    async::task<std::string, ipc::ReadError> read_message() override {
        co_return std::string();
    }

    async::task<void, ipc::Error> write_message(std::string_view) override {
        co_return;
    }

    async::task<void, ipc::Error> close_output() override {
        co_return;
    }

    ipc::Result<void> close() override {
        return {};
    }
};

}  // namespace

/// Test fixture with friend access to WorkerPool internals.
struct WorkerPoolFixture {
    using SlotState = WorkerPool::SlotState;

    AnomalyCapture anomalies;

    /// The workers' logs, and the unit every request a test sends indexes.
    TempDir tmp;

    std::string unit = tmp.path("unit.cpp");

    async::event_loop loop;
    TestHooks hooks;
    WorkerPool pool;

    /// Documents the fixture assigns on its own count from here, clear of
    /// the tests' own.
    std::uint32_t next_document = 1u << 20;

    WorkerPoolFixture() : pool(loop) {
        // Unstarted, the pool schedules with the defaults; lift the
        // background ceiling so the slots a test adds bound it, and let
        // memory admit everything.
        pool.scheduler = WorkerScheduler({.background_jobs = 64, .max_workers = 64});
        sample();
        tmp.touch("unit.cpp", "int x = 1;\n");
    }

    /// The crashes the pool reported, as WorkerCrash anomalies.
    std::size_t crashes() const {
        return anomalies.count(logging::AnomalyId::WorkerCrash);
    }

    /// A slot's process as a spawn leaves it, with no process behind it.
    WorkerPool::WorkerProcess& add_slot(bool stateful, bool alive) {
        auto& slots = pool.workers(stateful);
        slots.push_back({.name = std::format("{}-{}", stateful ? "SF" : "SL", slots.size())});
        auto& w = slots.back();
        w.peer = std::make_shared<ipc::BincodePeer>(loop, std::make_unique<NullTransport>());
        w.spawn_time = chrono::steady_clock::now();
        w.state = alive ? SlotState::Alive : SlotState::GivenUp;
        return w;
    }

    /// A stateless slot with no process behind it; one alive is in the
    /// scheduler's service.
    void add_stateless(bool alive = true) {
        auto idx = pool.stateless_workers.size();
        add_slot(false, alive);
        if(alive) {
            pool.scheduler.worker_ready(idx, WorkerPool::now());
        }
    }

    /// A stateful slot with no process behind it, `documents` assigned to
    /// it already.
    void add_stateful(bool alive = true, std::size_t documents = 0) {
        auto idx = pool.stateful_workers.size();
        add_slot(true, alive);
        for(std::size_t i = 0; i < documents; i += 1) {
            pool.residency.assign(next_document, idx, "");
            next_document += 1;
        }
    }

    /// Bring a dying stateless slot back into service, as a respawn would.
    void respawn(std::size_t idx) {
        auto& w = pool.stateless_workers[idx];
        w.state = SlotState::Alive;
        w.death = std::make_shared<WorkerDeath>();
        w.peer = std::make_shared<ipc::BincodePeer>(loop, std::make_unique<NullTransport>());
        pool.scheduler.worker_ready(idx, WorkerPool::now());
        pool.execute();
    }

    /// Hand the scheduler a look at memory, `later` from now: plenty unless
    /// told otherwise, with `memory` the own memory of every stateless
    /// worker in service.
    void sample(std::uint64_t headroom = 1ull << 40,
                std::uint64_t memory = 0,
                chrono::milliseconds later = {}) {
        std::vector<WorkerSample> workers;
        for(std::size_t idx = 0; idx < pool.stateless_workers.size(); idx += 1) {
            auto& w = pool.stateless_workers[idx];
            if(w.state == SlotState::Alive) {
                w.memory = memory;
                workers.push_back({.slot = idx, .memory = memory});
            }
        }
        SchedulerSample sample{.headroom = headroom,
                               .reserve = 512ull << 20,
                               .stateless_processes = workers.size()};
        pool.scheduler.sample(sample, workers, WorkerPool::now() + later);
        pool.execute();
    }

    /// A stateless request submitted as send_stateless does, held until the
    /// pointer goes: its end.
    std::unique_ptr<WorkerPool::PendingStateless> submit(worker::Priority priority) {
        auto id = pool.next_request;
        pool.next_request += 1;
        auto request = std::make_unique<WorkerPool::PendingStateless>(pool, id);
        pool.scheduler.submit(id, priority, {}, true, WorkerPool::now());
        pool.execute();
        return request;
    }

    /// A request in flight on the slot, as a send registers it.
    std::unique_ptr<WorkerPool::Inflight> inflight(RequestId id, std::string tag, bool build) {
        return std::make_unique<WorkerPool::Inflight>(pool, id, std::move(tag), build);
    }

    /// A stateful request sent to slot `idx`, as dispatch_stateful
    /// registers it with the scheduler.
    RequestId stateful_request(std::size_t idx, bool build = false) {
        auto id = pool.next_request;
        pool.next_request += 1;
        pool.scheduler.stateful_begin(id, idx, build, WorkerPool::now());
        pool.scheduler.stateful_started(id, WorkerPool::now());
        return id;
    }

    void kill(std::size_t idx,
              bool stateful,
              scheduler::KillReason reason,
              std::vector<RequestId> requests = {}) {
        pool.kill_worker(
            {.slot = idx, .stateful = stateful, .reason = reason, .requests = std::move(requests)});
    }

    /// As stop() leaves the pool before its workers are reaped.
    void mark_stopped() {
        pool.stop_scope.cancel();
    }

    void set_max_crash_streak(unsigned n) {
        pool.options.max_crash_streak = n;
    }

    void set_crash_streak(std::size_t idx, bool stateful, unsigned streak) {
        pool.slot(idx, stateful).crash_streak = streak;
    }

    void set_uptime(std::size_t idx, bool stateful, chrono::milliseconds uptime) {
        pool.slot(idx, stateful).spawn_time = chrono::steady_clock::now() - uptime;
    }

    std::size_t assign_worker(std::uint32_t path_id) {
        auto assignment = pool.assign_worker(path_id, "");
        return assignment ? assignment->worker : SIZE_MAX;
    }

    /// A worker's own failure by default: SIGSEGV, not an outside kill.
    bool simulate_crash(std::size_t index, bool stateful, int exit_code = 0, int exit_signal = 11) {
        return pool.process_crash(index, stateful, exit_code, exit_signal);
    }

    void mark_dead(std::size_t idx, bool stateful = false) {
        pool.mark_worker_dead(idx, stateful, false);
    }

    void set_scaling_down(std::size_t idx) {
        pool.stateless_workers[idx].scaling_down = true;
    }

    bool scaling_down(std::size_t idx) const {
        return pool.stateless_workers[idx].scaling_down;
    }

    /// The dying worker named the request it ran, as its crash report
    /// would.
    void set_named(std::size_t idx, bool stateful, std::string tag) {
        pool.slot(idx, stateful).death->named.push_back(std::move(tag));
    }

    /// The worker's last stderr, as its drain would have kept it.
    void set_stderr(std::size_t idx, std::string crashed_in, bool out_of_memory) {
        auto report = std::make_shared<StderrReport>();
        report->crashed_in = std::move(crashed_in);
        report->out_of_memory = out_of_memory;
        pool.stateless_workers[idx].stderr_report = std::move(report);
    }

    std::shared_ptr<WorkerDeath> death(std::size_t idx, bool stateful) {
        return pool.slot(idx, stateful).death;
    }

    void set_deadlines(chrono::milliseconds build, chrono::milliseconds query) {
        pool.options.build_deadline = build;
        pool.options.query_deadline = query;
    }

    static WorkerPool::CrashOutput crash_output(llvm::StringRef log, std::size_t from) {
        return WorkerPool::crash_output(log, from);
    }

    static ipc::Error death_error(const WorkerDeath& death, llvm::StringRef tag) {
        return WorkerPool::death_error(death, tag, "sf:0:1");
    }

    struct Delivery {
        int sends = 0;
        int charges = 0;
        bool answered = false;
    };

    /// deliver() over sends that fail with `codes` in turn, each death of
    /// stateful slot 0 in an incarnation its streak never counted.
    Delivery deliver_through(std::vector<protocol::integer> codes) {
        std::vector<protocol::Error> errors;
        for(auto code: codes) {
            errors.push_back({code, "scripted", worker::death_identity(0, 0, true)});
        }
        return deliver_failing(std::move(errors));
    }

    /// deliver() over sends that fail with `errors` in turn and answer once
    /// the errors run out.
    Delivery deliver_failing(std::vector<protocol::Error> errors) {
        Delivery delivery;
        run([&]() -> async::task<> {
            auto result = co_await deliver(
                pool,
                true,
                [&]() -> RequestResult<worker::HoverParams> {
                    auto send = static_cast<std::size_t>(delivery.sends);
                    delivery.sends += 1;
                    if(send < errors.size()) {
                        co_return kotatsu::outcome_error(errors[send]);
                    }
                    co_return std::nullopt;
                },
                [&](const ipc::Error&) { delivery.charges += 1; });
            delivery.answered = result.has_value();
        });
        return delivery;
    }

    void set_revive_after(chrono::milliseconds cooldown) {
        pool.options.revive_after = cooldown;
    }

    /// The cooldown of given-up stateless slot `idx` ran out when the pool
    /// looks for the slots due a revival, as its sample tick does.
    void cooldown_over(std::size_t idx) {
        pool.stateless_workers[idx].revive_at = chrono::steady_clock::now();
        pool.revive_due();
    }

    void set_max_stateless(std::size_t n) {
        pool.options.max_stateless = n;
    }

    bool slot_scaled_down(std::size_t idx) const {
        return pool.stateless_workers[idx].state == WorkerPool::SlotState::ScaledDown;
    }

    bool slot_given_up(std::size_t idx, bool stateful = false) const {
        return pool.workers(stateful)[idx].state == WorkerPool::SlotState::GivenUp;
    }

    std::size_t stateless_count() const {
        return pool.stateless_workers.size();
    }

    void tick_oom_scores(std::uint64_t memory_limit) {
        pool.tick_oom_scores(memory_limit);
    }

    chrono::milliseconds backoff_delay(unsigned streak) {
        return pool.backoff_delay(streak);
    }

    void scale_up() {
        pool.scale_up_worker();
    }

    bool start(std::uint32_t stateless = 2, std::uint32_t stateful = 0) {
        auto options = worker_options(tmp, stateless, stateful);
        options.max_stateless = 8;
        options.build_deadline = pool.options.build_deadline;
        options.query_deadline = pool.options.query_deadline;
        return pool.start(options);
    }

    async::task<> stop() {
        return pool.stop();
    }

    template <typename F>
    void run(F&& coro_factory) {
        loop.schedule(coro_factory());
        loop.run();
    }

    void kill_worker(std::size_t idx, int signal = 9) {
        pool.stateless_workers[idx].proc.kill(signal);
    }

    /// The request a send in flight is known to the scheduler by; the pool
    /// holds no other.
    RequestId only_request() const {
        ZASSERT(pool.pending.size() == 1);
        return pool.pending.begin()->first;
    }

    worker::CompileUnitParams index_params() const {
        worker::CompileUnitParams params;
        params.index = true;
        params.file = unit;
        params.directory = "/tmp";
        params.arguments = make_args(unit);
        return params;
    }

    /// Send stateless worker 0 a request that runs there when this returns:
    /// the spawn runs the sender up to its wait for the reply, so what the
    /// test does next in this turn of the loop finds it in flight. It ends
    /// by the time `group` is joined, the error it failed with in `error`.
    void send_running(async::task_group<>& group,
                      std::optional<ipc::Error>& error,
                      StatelessOptions options = {}) {
        group.spawn(send_unit(error, options));
        ZASSERT(running_on(0) == 1u);
    }

    async::task<> send_unit(std::optional<ipc::Error>& error, StatelessOptions options) {
        auto result = co_await pool.send_stateless(index_params(), options);
        if(!result.has_value()) {
            error = result.error();
        }
    }

    /// Kill stateless worker 0 while it runs a request: a death that spends
    /// the slot's budget on every platform, Windows included, which can
    /// send a worker no signal of its own failures.
    async::task<> kill_running_worker() {
        async::task_group<> group;
        std::optional<ipc::Error> error;
        send_running(group, error);
        kill_worker(0);
        co_await group.join();
    }

    std::size_t capacity() const {
        return pool.capacity(false);
    }

    std::size_t documents_on(std::size_t idx) const {
        return pool.residency.documents_on(idx);
    }

    /// The document's compile left an AST on its worker.
    void compiled(std::uint32_t path_id) {
        pool.residency.compiled(path_id, pool.residency.assignment(path_id)->id, true);
    }

    bool assigned(std::uint32_t path_id) const {
        return pool.residency.assignment(path_id).has_value();
    }

    std::size_t worker_of(std::uint32_t path_id) const {
        return pool.residency.assignment(path_id)->worker;
    }

    SlotState state(std::size_t idx, bool stateful = false) const {
        return pool.workers(stateful)[idx].state;
    }

    unsigned generation(std::size_t idx, bool stateful = false) const {
        return pool.workers(stateful)[idx].generation;
    }

    bool killed_on_purpose(std::size_t idx) const {
        return pool.stateless_workers[idx].killed_on_purpose;
    }

    unsigned crash_streak(std::size_t idx, bool stateful = false) const {
        return pool.workers(stateful)[idx].crash_streak;
    }

    bool worker_alive(std::size_t idx) const {
        return pool.stateless_workers[idx].state == SlotState::Alive;
    }

    /// Returns once stateless slot `idx` serves: spawned, respawned, revived
    /// or refilled.
    async::task<> serves(std::size_t idx) {
        while(!worker_alive(idx)) {
            pool.capacity_returned.reset();
            co_await pool.capacity_returned.wait();
        }
    }

    /// Returns once the pool has handled the exit of the process now in
    /// stateless slot `idx`.
    async::task<> exited(std::size_t idx) {
        auto death = pool.stateless_workers[idx].death;
        co_await death->done.wait();
    }

    /// Park the work of the next request like `params` where it starts in
    /// its worker (see TestHooks::gate); returns the gate's id.
    template <typename Params>
    std::uint64_t gate(const Params& params) {
        pool.hooks = &hooks;
        return hooks.gate(worker::crash_tag(params));
    }

    int worker_pid(std::size_t idx) const {
        return pool.stateless_workers[idx].proc.pid();
    }

    /// The stateless requests the scheduler runs on slot `idx`.
    std::size_t running_on(std::size_t idx) const {
        return pool.scheduler.running_on(idx, false);
    }

    bool pending(RequestId id) const {
        return pool.pending.contains(id);
    }

    void fail_pending() {
        pool.fail_pending_requests();
    }

    void scale_down(std::size_t idx) {
        pool.scale_down_worker(idx);
    }

    /// End the link to the worker as its own exit would, from this side.
    void close_link(std::size_t idx) {
        pool.stateless_workers[idx].peer->close();
    }

    /// Its sender cancelled the request.
    void cancel(RequestId id) {
        pool.scheduler.cancel(id, WorkerPool::now());
        pool.execute();
    }

    void sample_pool() {
        pool.sample();
    }

    std::uint64_t memory(std::size_t idx, bool stateful) {
        return pool.slot(idx, stateful).memory;
    }

    /// Index `file` on stateless worker 0, sampling it all along. Returns
    /// the most sampled.
    async::task<std::uint64_t> index_sampled(const std::string& file) {
        auto params = index_params();
        params.file = file;
        params.arguments = make_args(file);
        std::uint64_t peak = 0;
        bool answered = false;
        auto sender = [&]() -> async::task<> {
            auto result = co_await pool.send_stateless(params);
            ZEXPECT(result);
            answered = true;
        };
        auto sampler = [&]() -> async::task<> {
            while(!answered) {
                sample_pool();
                peak = std::max(peak, memory(0, false));
                // No event: a worker's memory grows unannounced.
                co_await async::sleep(chrono::milliseconds(50), loop);
            }
        };
        co_await async::when_all(sender(), sampler());
        co_return peak;
    }
};

namespace {

constexpr std::uint64_t MiB = 1ull << 20;

/// A unit big enough to tell in its worker's memory: indexing it reaches
/// 320 to 560 MiB.
std::string big_unit(TempDir& tmp) {
    std::string values = "int values[] = {";
    for(int i = 0; i < 2'000'000; i += 1) {
        values += std::to_string(i);
        values += ',';
    }
    values += "};\n";
    tmp.touch("big.cpp", values);
    return tmp.path("big.cpp");
}

ZEST_SUITE(WorkerPoolStateful) {

ZEST_CASE(AssignsLeastLoaded) {
    // A new document goes to the live worker with the fewest documents.
    WorkerPoolFixture f;
    f.add_stateful(false, 0);
    f.add_stateful(true, 5);
    f.add_stateful(true, 2);
    f.add_stateful(true, 8);
    ZEXPECT(f.assign_worker(100) == 2u);
    ZEXPECT(f.documents_on(2) == 3u);
    ZEXPECT(f.worker_of(100) == 2u);
}

ZEST_CASE(KeepsAssignment) {
    // A document already assigned stays on its worker, the least loaded or
    // not.
    WorkerPoolFixture f;
    f.add_stateful(true, 0);
    f.add_stateful(true, 0);
    auto worker = f.assign_worker(100);
    ZEXPECT(f.assign_worker(100) == worker);
    ZEXPECT(f.documents_on(worker) == 1u);
}

ZEST_CASE(AllDeadNoAssignment) {
    WorkerPoolFixture f;
    f.add_stateful(false, 0);
    f.add_stateful(false, 0);
    ZEXPECT(f.assign_worker(100) == SIZE_MAX);
    // A failed assignment must not pin the document to a dead worker.
    ZEXPECT(!f.assigned(100));
}

ZEST_CASE(DeathClearsAssignments) {
    WorkerPoolFixture f;
    f.add_stateful(true, 0);
    f.add_stateful(true, 0);
    f.assign_worker(100);
    f.assign_worker(200);
    f.assign_worker(300);
    ZEXPECT(f.documents_on(0) == 2u);
    f.mark_dead(0, true);
    ZEXPECT(f.documents_on(0) == 0u);
    ZEXPECT(!f.assigned(100));
    ZEXPECT(!f.assigned(300));
    ZEXPECT(f.assigned(200));
}

};  // ZEST_SUITE(WorkerPoolStateful)

ZEST_SUITE(WorkerPoolActions) {

ZEST_CASE(DispatchFillsSlot) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    auto request = f.submit(worker::Priority::High);
    ZEXPECT(request->ready.is_set());
    ZEXPECT(request->slot == 0u);
    ZEXPECT(request->generation == f.generation(0));
    ZEXPECT(f.running_on(0) == 1u);
}

ZEST_CASE(FinishDispatchesNext) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto first = f.submit(worker::Priority::Low);
    auto second = f.submit(worker::Priority::Low);
    ZEXPECT(first->slot.has_value());
    ZEXPECT(!second->ready.is_set());
    first.reset();
    ZEXPECT(second->slot == 0u);
}

ZEST_CASE(QueuedEndLeavesQueue) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto running = f.submit(worker::Priority::Low);
    auto queued = f.submit(worker::Priority::Low);
    auto id = queued->id;
    queued.reset();
    ZEXPECT(!f.pending(id));
    // The slot that frees finds nothing left to run.
    running.reset();
    ZEXPECT(f.running_on(0) == 0u);
}

ZEST_CASE(StaleEndSparesSlot) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto stale = f.submit(worker::Priority::High);
    ZASSERT(stale->slot == 0u);
    // The worker dies before its request's sender resumes; the request
    // after it runs on the respawned worker.
    f.mark_dead(0);
    f.respawn(0);
    auto next = f.submit(worker::Priority::High);
    ZASSERT(next->slot == 0u);
    stale.reset();
    ZEXPECT(f.running_on(0) == 1u);
    next.reset();
    ZEXPECT(f.running_on(0) == 0u);
}

ZEST_CASE(ForegroundCancelsBackground) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto background = f.submit(worker::Priority::Low);
    ZASSERT(background->slot.has_value());
    auto foreground = f.submit(worker::Priority::High);
    ZEXPECT(!foreground->ready.is_set());
    ZEXPECT(background->preempt.cancelled());
    background.reset();
    ZEXPECT(foreground->slot == 0u);
}

ZEST_CASE(FailWakesQueuedOnly) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto running = f.submit(worker::Priority::High);
    auto queued = f.submit(worker::Priority::High);
    running->ready.reset();
    f.fail_pending();
    ZEXPECT(queued->ready.is_set());
    ZEXPECT(!queued->slot.has_value());
    ZEXPECT(!running->ready.is_set());
}

ZEST_CASE(ActivityNarrowsBackground) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    ZEXPECT(f.pool.background_limit() == 64u);
    f.pool.user_activity();
    ZEXPECT(f.pool.background_limit() == 1u);
}

ZEST_CASE(MemoryKillRecordsDeath) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    f.sample(1ull << 40, 3ull << 30);
    auto death = f.death(0, false);
    f.kill(0, false, scheduler::KillReason::Memory, {request->id});

    ZEXPECT(f.state(0) == WorkerPoolFixture::SlotState::Dying);
    ZEXPECT(f.killed_on_purpose(0));
    ZEXPECT(death->out_of_memory);
    ZEXPECT(death->memory == 3ull << 30);
    ZEXPECT(death->alone);
    ZEXPECT(death->named.empty());
    // The scheduler forgot the request with its worker.
    ZEXPECT(f.running_on(0) == 0u);
    // A kill on purpose is not a crash: no report, no crash accounting.
    ZEXPECT(f.crashes() == 0u);
    ZEXPECT(f.crash_streak(0) == 0u);
}

ZEST_CASE(MemoryKillKeepsPeak) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    f.sample(1ull << 40, 3ull << 30);
    f.sample(1ull << 40, 2ull << 30);
    auto death = f.death(0, false);
    f.kill(0, false, scheduler::KillReason::Memory, {request->id});
    ZEXPECT(death->memory == 3ull << 30);
}

ZEST_CASE(CompanyIsNotAlone) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    auto background = f.submit(worker::Priority::Low);
    auto foreground = f.submit(worker::Priority::High);
    auto death = f.death(0, false);
    f.kill(0, false, scheduler::KillReason::Memory, {background->id});
    ZEXPECT(death->out_of_memory);
    ZEXPECT(!death->alone);
}

ZEST_CASE(KillCreditsHealthyRun) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    auto young = f.submit(worker::Priority::Low);
    f.set_crash_streak(0, false, 2);
    f.set_uptime(0, false, chrono::milliseconds(60'000));
    f.set_crash_streak(1, false, 2);
    f.set_uptime(1, false, chrono::milliseconds(0));

    f.kill(0, false, scheduler::KillReason::Memory, {request->id});
    f.kill(1, false, scheduler::KillReason::CancelGrace, {young->id});

    // The healthy interval before the kill clears the stale streak, exactly
    // as the next crash's accounting would have; a slot that has not
    // earned it keeps its streak: a kill on purpose neither punishes nor
    // forgives.
    ZEXPECT(f.crash_streak(0) == 0u);
    ZEXPECT(f.crash_streak(1) == 2u);
}

ZEST_CASE(GraceKillIsLost) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    auto death = f.death(0, false);
    f.kill(0, false, scheduler::KillReason::CancelGrace, {request->id});
    ZEXPECT(f.killed_on_purpose(0));
    ZEXPECT(death->ignored_cancel);
    ZEXPECT(!death->out_of_memory);
    ZEXPECT(death->named.empty());
    // A run that never stopped spends its sender's retries.
    ZEXPECT(WorkerPoolFixture::death_error(*death, "clice/worker/compileUnit /a.cpp").code ==
            worker::dispatch_errc::worker_lost);
}

ZEST_CASE(DeadlineKillNames) {
    WorkerPoolFixture f;
    f.set_deadlines(chrono::seconds(10), chrono::seconds(1));
    f.add_stateful();
    auto query = f.stateful_request(0);
    auto hover = f.inflight(query, "clice/worker/hover /b.cpp", false);
    auto other = f.stateful_request(0);
    auto links = f.inflight(other, "clice/worker/documentLink /c.cpp", false);
    auto death = f.death(0, true);
    // One kill names every overdue request of the worker.
    f.kill(0, true, scheduler::KillReason::Deadline, {query, other});
    ZEXPECT(f.state(0, true) == WorkerPoolFixture::SlotState::Dying);
    ZEXPECT(death->named.size() == 2u);
    ZEXPECT(WorkerPoolFixture::death_error(*death, "clice/worker/hover /b.cpp").code ==
            worker::dispatch_errc::worker_crashed);
    ZEXPECT(WorkerPoolFixture::death_error(*death, "clice/worker/documentLink /c.cpp").code ==
            worker::dispatch_errc::worker_crashed);
    ZEXPECT(f.death(0, true)->cause == "killed after running for over 1 seconds");

    f.add_stateless();
    f.add_stateless();
    auto run = f.submit(worker::Priority::Low);
    auto index = f.inflight(run->id, "clice/worker/compileUnit /c.cpp", true);
    f.kill(0, false, scheduler::KillReason::Deadline, {run->id});
    ZEXPECT(f.death(0, false)->named[0] == "clice/worker/compileUnit /c.cpp");
    ZEXPECT(f.death(0, false)->cause == "killed after over 10 seconds of CPU time");
    ZEXPECT(!f.killed_on_purpose(0));

    auto stuck = f.submit(worker::Priority::Low);
    ZASSERT(stuck->slot == 1u);
    auto stalled = f.inflight(stuck->id, "clice/worker/compileUnit /d.cpp", true);
    f.kill(1, false, scheduler::KillReason::Stalled, {stuck->id});
    ZEXPECT(f.death(1, false)->named[0] == "clice/worker/compileUnit /d.cpp");
    ZEXPECT(f.death(1, false)->cause == "killed after 300 seconds without using the CPU");
}

ZEST_CASE(AllocationFailureChargesNothing) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    f.set_crash_streak(0, false, 1);
    // The abort an allocation failure ends in names its request.
    f.set_stderr(0, "clice/worker/compileUnit /a.cpp", true);

    ZEXPECT(f.simulate_crash(0, false, 0, 6));

    auto death = f.death(0, false);
    ZEXPECT(death->out_of_memory);
    ZEXPECT(death->alone);
    ZASSERT(death->named.size() == 1u);
    ZEXPECT(death->named[0] == "clice/worker/compileUnit /a.cpp");
    ZEXPECT(death->cause == "ran out of memory");
    ZEXPECT(f.crash_streak(0) == 1u);
    ZEXPECT(f.anomalies.trapped.empty());

    auto own = WorkerPoolFixture::death_error(*death, "clice/worker/compileUnit /a.cpp");
    ZEXPECT(own.code == worker::dispatch_errc::out_of_memory);
    ZASSERT(own.data.has_value());
    ZEXPECT((*own.data)["named"].get_bool() == true);
    ZEXPECT((*own.data)["alone"].get_bool() == true);
    ZEXPECT(worker::death_of(own) == "sf:0:1");

    auto other = WorkerPoolFixture::death_error(*death, "clice/worker/compileUnit /b.cpp");
    ZEXPECT(other.code == worker::dispatch_errc::out_of_memory);
    ZASSERT(other.data.has_value());
    ZEXPECT((*other.data)["named"].get_bool() == false);
}

ZEST_CASE(StoppedPoolSchedulesNothing) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    ZEXPECT(f.pool.schedulable_stateless() == 2u);
    f.mark_stopped();
    ZEXPECT(f.pool.schedulable_stateless() == 0u);
}

};  // ZEST_SUITE(WorkerPoolActions)

ZEST_SUITE(WorkerPoolCrash) {

ZEST_CASE(StatelessCleanup) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    ZASSERT(request->slot == 0u);

    f.simulate_crash(0, false);

    ZEXPECT(f.pool.schedulable_stateless() == 1u);
    ZEXPECT(f.running_on(0) == 0u);
}

ZEST_CASE(StatefulLostDocuments) {
    WorkerPoolFixture f;
    f.add_stateful(true, 0);
    f.add_stateful(true, 0);

    // Deterministic: first two go to worker 0 (least loaded), third to worker 1
    auto w0 = f.assign_worker(100);
    auto w1 = f.assign_worker(200);
    f.assign_worker(300);
    ZASSERT(w0 != w1);

    // Record which docs worker 0 owns before crashing it
    llvm::SmallVector<std::uint32_t> expected;
    for(auto id: {100u, 200u, 300u}) {
        if(f.worker_of(id) == 0)
            expected.push_back(id);
    }

    f.simulate_crash(0, true);

    ZEXPECT(f.crashes() == 1u);
    ZEXPECT(f.state(0, true) == WorkerPoolFixture::SlotState::Dying);

    for(auto path_id: expected) {
        ZEXPECT(!f.assigned(path_id));
    }

    // Other worker's documents are preserved
    for(auto id: {100u, 200u, 300u}) {
        if(!ranges::contains(expected, id))
            ZEXPECT(f.assigned(id));
    }
}

ZEST_CASE(CrashReportsAnomaly) {
    /// Production trigger for the WorkerCrash anomaly: process_crash is the
    /// exact site the pool reports from.
    WorkerPoolFixture f;
    f.add_stateless();

    f.simulate_crash(0, false, 0, 11);

    ZEXPECT(f.anomalies.trapped == std::vector{logging::AnomalyId::WorkerCrash});
}

ZEST_CASE(SpawnFailReportsAnomaly) {
    /// Production trigger for the WorkerSpawnFail anomaly.
    WorkerPoolFixture f;

    auto opts = worker_options(f.tmp, 1, 0);
    opts.program = "/nonexistent/clice-binary";
    ZEXPECT(!f.pool.start(opts));

    ZEXPECT(f.anomalies.trapped == std::vector{logging::AnomalyId::WorkerSpawnFail});
}

ZEST_CASE(OperationalErrorCodes) {
    /// Dispatch failures marked operational must never classify as anomalies.
    using protocol::Error;
    ZEXPECT(worker::is_operational_error(Error{worker::dispatch_errc::cancelled, "x"}));
    ZEXPECT(worker::is_operational_error(Error{worker::dispatch_errc::worker_unavailable, "x"}));
    ZEXPECT(worker::is_operational_error(Error{worker::dispatch_errc::worker_crashed, "x"}));
    ZEXPECT(worker::is_operational_error(Error{worker::dispatch_errc::worker_lost, "x"}));
    ZEXPECT(worker::is_operational_error(Error{worker::dispatch_errc::worker_died, "x"}));
    ZEXPECT(worker::is_operational_error(Error{worker::dispatch_errc::out_of_memory, "x"}));
    ZEXPECT(worker::is_operational_error(Error{worker::dispatch_errc::insufficient_memory, "x"}));
    ZEXPECT(!worker::is_operational_error(Error{"plain failure"}));
}

ZEST_CASE(TransportErrorClassification) {
    /// A closed link is ConnectionClosed; remote handler errors carry other
    /// codes and must pass through.
    using protocol::Error;
    using protocol::ErrorCode;
    ZEXPECT(worker::is_transport_error(Error{ErrorCode::ConnectionClosed, "peer closed"}));
    ZEXPECT(!worker::is_transport_error(Error{"handler failed"}));
    ZEXPECT(!worker::is_transport_error(Error{ErrorCode::InternalError, "handler threw"}));
    ZEXPECT(!worker::is_transport_error(Error{ErrorCode::RequestCancelled, "cancelled"}));
}

ZEST_CASE(DeathTellsSignal) {
    WorkerPoolFixture f;
    f.add_stateless();

    f.simulate_crash(0, false, 0, 11);

    ZEXPECT(f.crashes() == 1u);
    ZEXPECT(llvm::StringRef(f.death(0, false)->cause).starts_with("killed by signal 11"));
}

ZEST_CASE(CrashQuotesOwnLog) {
    // The worker's log holds every incarnation of its slot: the crash
    // quotes the dead one's lines, then its crash's line and stack trace.
    std::string log = "first incarnation\n";
    auto from = log.size();
    log +=
        "second incarnation\nAssertion failed\n[t] [fatal] clice crashed\n"
        "=== CRASH STACK TRACE ===\nclice 1 t\n0x1 frame\n";
    auto crashed = WorkerPoolFixture::crash_output(log, from);
    ZEXPECT(crashed.lines == "second incarnation\nAssertion failed");
    ZEXPECT(crashed.trace ==
            "[t] [fatal] clice crashed\n=== CRASH STACK TRACE ===\nclice 1 t\n0x1 frame");

    // A killed worker wrote no trace.
    ZEXPECT(WorkerPoolFixture::crash_output("killed\n", 0).trace.empty());

    // A long output keeps its last whole lines.
    std::string lines;
    for(int i = 0; i < 1000; i += 1) {
        lines += std::format("line {}\n", i);
    }
    auto output = WorkerPoolFixture::crash_output(lines, 0).lines;
    ZEXPECT(output.size() <= 4096u);
    ZEXPECT(output.starts_with("line "));
    ZEXPECT(output.ends_with("line 999"));
}

ZEST_CASE(DeathTellsExitCode) {
    WorkerPoolFixture f;
    f.add_stateless();

    f.simulate_crash(0, false, 42, 0);

    ZEXPECT(f.crashes() == 1u);
    ZEXPECT(f.death(0, false)->cause == "exited with code 42");
}

ZEST_CASE(WillRestartWithinBudget) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.set_max_crash_streak(3);
    f.set_crash_streak(0, false, 1);

    auto should_restart = f.simulate_crash(0, false);

    ZEXPECT(should_restart);
    ZEXPECT(f.crash_streak(0) == 2u);
}

ZEST_CASE(CrashBudgetExhausted) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.set_max_crash_streak(3);
    f.set_crash_streak(0, false, 3);

    auto should_restart = f.simulate_crash(0, false);

    ZEXPECT(!should_restart);
    ZEXPECT(f.state(0) == WorkerPoolFixture::SlotState::GivenUp);
}

ZEST_CASE(HealthyUptimeResetsStreak) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.set_max_crash_streak(3);
    f.set_crash_streak(0, false, 3);
    // Ran healthily past the reset threshold: this crash starts a new streak
    // instead of exhausting the budget.
    f.set_uptime(0, false, chrono::milliseconds(60'000));

    auto should_restart = f.simulate_crash(0, false);

    ZEXPECT(should_restart);
    ZEXPECT(f.crash_streak(0) == 1u);
}

ZEST_CASE(ExemptDeathGivesBack) {
    // A death that named no request counts against its slot, until deliver
    // finds the request dying alone twice: then it was the request's doing
    // and spends no budget, once.
    WorkerPoolFixture f;
    f.add_stateful(true);
    f.simulate_crash(0, true);
    ZEXPECT(f.crash_streak(0, true) == 1u);

    ipc::Error died{worker::dispatch_errc::worker_died,
                    "killed by signal 9 (SIGKILL)",
                    worker::death_identity(0, 0, true)};
    f.pool.exempt_death(died);
    ZEXPECT(f.crash_streak(0, true) == 0u);
    f.pool.exempt_death(died);
    ZEXPECT(f.crash_streak(0, true) == 0u);

    // A death the streak did not count gives nothing back.
    f.set_crash_streak(0, true, 2);
    f.pool.exempt_death(ipc::Error{worker::dispatch_errc::worker_died,
                                   "killed",
                                   worker::death_identity(0, 7, true)});
    ZEXPECT(f.crash_streak(0, true) == 2u);
}

ZEST_CASE(TwiceNamelessGivesBack) {
    // A request found dying alone twice was the killer: the two deaths it
    // took spend nothing of its slot's budget.
    using namespace worker::dispatch_errc;
    WorkerPoolFixture f;
    f.add_stateless();
    f.simulate_crash(0, false);
    f.respawn(0);
    f.simulate_crash(0, false);
    ZEXPECT(f.crash_streak(0) == 2u);

    auto delivery = f.deliver_failing({
        {worker_died, "killed by signal 9 (SIGKILL)", worker::death_identity(0, 0, false)},
        {worker_died, "killed by signal 9 (SIGKILL)", worker::death_identity(0, 1, false)},
    });
    ZEXPECT(delivery.charges == 1);
    ZEXPECT(f.crash_streak(0) == 0u);
}

ZEST_CASE(NamedCrashKeepsBudget) {
    WorkerPoolFixture f;
    f.add_stateful(true);
    f.set_crash_streak(0, true, 2);
    f.set_named(0, true, "clice/worker/compile /a.cpp");

    // A death that names its request is that request's content's doing:
    // the streak stays where it was and the slot respawns.
    auto should_restart = f.simulate_crash(0, true);

    ZEXPECT(should_restart);
    ZEXPECT(f.crash_streak(0, true) == 2u);
}

ZEST_CASE(IdleKillKeepsBudget) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.set_max_crash_streak(3);

    // A terminated session, or an idle worker the OOM killer or a user
    // killed, says nothing about the slot: SIGHUP, SIGINT, SIGKILL and
    // SIGTERM in a row leave the budget whole.
    for(int signal: {1, 2, 9, 15}) {
        ZEXPECT(f.simulate_crash(0, false, 0, signal));
    }
    ZEXPECT(f.crash_streak(0) == 0u);

    f.simulate_crash(0, false, 0, 11);
    ZEXPECT(f.crash_streak(0) == 1u);
}

ZEST_CASE(BusyKillSpendsBudget) {
    WorkerPoolFixture f;
    f.add_stateful(true);

    // Killed while compiling several documents, none of which is charged:
    // the budget alone slows a load that keeps getting killed.
    f.stateful_request(0, true);
    f.stateful_request(0, true);
    f.simulate_crash(0, true, 0, 9);
    ZEXPECT(f.crash_streak(0, true) == 1u);

    // So does one killed between requests while it holds documents.
    f.add_stateful(true);
    ZASSERT(f.assign_worker(1) == 1u);
    f.simulate_crash(1, true, 0, 9);
    ZEXPECT(f.crash_streak(1, true) == 1u);
}

ZEST_CASE(DeathNamesItsRequest) {
    WorkerDeath death;
    death.cause = "killed by signal 11 (SIGSEGV)";
    death.named = {"clice/worker/compile /a.cpp"};

    using namespace worker::dispatch_errc;
    auto own = WorkerPoolFixture::death_error(death, "clice/worker/compile /a.cpp");
    ZEXPECT(own.code == worker_crashed);
    ZEXPECT(own.message == death.cause);
    ZEXPECT(worker::death_of(own) == "sf:0:1");
    ZEXPECT(WorkerPoolFixture::death_error(death, "clice/worker/compile /b.cpp").code ==
            worker_lost);

    death.named.clear();
    ZEXPECT(WorkerPoolFixture::death_error(death, "clice/worker/compile /a.cpp").code ==
            worker_died);

    // Among several requests a nameless death accuses none of them.
    death.in_flight = 2;
    ZEXPECT(WorkerPoolFixture::death_error(death, "clice/worker/compile /a.cpp").code ==
            worker_lost);
}

ZEST_CASE(MemoryErrorCarriesData) {
    WorkerDeath death;
    death.cause = "killed to free memory";
    death.out_of_memory = true;
    death.memory = 3ull << 30;
    death.alone = true;
    death.in_flight = 1;

    auto error = WorkerPoolFixture::death_error(death, "clice/worker/compileUnit /a.cpp");
    ZEXPECT(error.code == worker::dispatch_errc::out_of_memory);
    ZEXPECT(error.message == death.cause);
    ZASSERT(error.data.has_value());
    ZEXPECT((*error.data)["memory"].get_uint() == 3ull << 30);
    ZEXPECT((*error.data)["alone"].get_bool() == true);
}

ZEST_CASE(DeathCountsCompany) {
    WorkerPoolFixture f;
    f.add_stateful(true);
    f.add_stateful(true);
    f.stateful_request(0, true);
    f.stateful_request(1, true);
    f.stateful_request(1, true);
    auto lone = f.death(0, true);
    auto shared = f.death(1, true);

    f.mark_dead(0, true);
    f.mark_dead(1, true);

    ZEXPECT(lone->in_flight == 1u);
    ZEXPECT(shared->in_flight == 2u);
    ZEXPECT(!lone->alone);
    ZEXPECT(!shared->alone);

    WorkerPoolFixture solo;
    solo.add_stateful(true);
    solo.stateful_request(0, true);
    auto alone = solo.death(0, true);
    solo.mark_dead(0, true);
    ZEXPECT(alone->in_flight == 1u);
    ZEXPECT(alone->alone);

    // A lone stateful request on a worker that also holds other resident
    // documents is not alone: those peers may have filled the worker's memory.
    WorkerPoolFixture crowded;
    crowded.add_stateful(true);
    crowded.assign_worker(1);
    crowded.assign_worker(2);
    crowded.stateful_request(0, true);
    auto peers = crowded.death(0, true);
    crowded.mark_dead(0, true);
    ZEXPECT(peers->in_flight == 1u);
    ZEXPECT(peers->documents == 2u);
    ZEXPECT(!peers->alone);
}

ZEST_CASE(DeathFreesDocuments) {
    WorkerPoolFixture f;
    f.add_stateful(true);
    f.add_stateful(true);
    ZASSERT(f.assign_worker(1) == 0u);

    // A request routed in the window before the crash report must not
    // reach the corpse: the death itself frees the document.
    f.mark_dead(0, true);
    ZEXPECT(f.assign_worker(1) == 1u);

    f.simulate_crash(0, true);
    ZEXPECT(f.worker_of(1) == 1u);
}

ZEST_CASE(DeliverChargesOwnCrash) {
    WorkerPoolFixture f;
    auto delivery = f.deliver_through({worker::dispatch_errc::worker_crashed});
    ZEXPECT(delivery.sends == 1);
    ZEXPECT(delivery.charges == 1);
    ZEXPECT(!delivery.answered);
}

ZEST_CASE(DeliverResendsVictimsOnce) {
    using namespace worker::dispatch_errc;
    // A death of another request's doing, one that named no request, or
    // one of memory running out is resent once.
    for(auto code: {worker_lost, worker_died, out_of_memory}) {
        WorkerPoolFixture f;
        auto delivery = f.deliver_through({code});
        ZEXPECT(delivery.sends == 2);
        ZEXPECT(delivery.charges == 0);
        ZEXPECT(delivery.answered);
    }
    // Only once, and a second death charges the request only when neither
    // named one.
    for(auto codes: {
            std::vector{worker_lost, worker_lost},
            std::vector{worker_died, worker_lost},
            std::vector{worker_lost, worker_died}
    }) {
        WorkerPoolFixture f;
        auto delivery = f.deliver_through(codes);
        ZEXPECT(delivery.sends == 2);
        ZEXPECT(delivery.charges == 0);
        ZEXPECT(!delivery.answered);
    }
    WorkerPoolFixture f;
    f.add_stateful(true);
    auto delivery = f.deliver_through({worker_died, worker_died});
    ZEXPECT(delivery.sends == 2);
    ZEXPECT(delivery.charges == 1);
    ZEXPECT(!delivery.answered);
}

ZEST_CASE(DeliverChargesOwnAllocationFailure) {
    using worker::dispatch_errc::out_of_memory;
    auto oom = [](bool named, bool alone) {
        return protocol::Error{
            out_of_memory,
            "ran out of memory",
            codec::dyn::Value{{"memory", std::uint64_t{0}},
                              {"alone", alone},
                              {"named", named},
                              {"death", worker::death_identity(0, 0, true)}},
        };
    };

    // An allocation failure named on this request while running alone charges
    // immediately without a redundant retry.
    {
        WorkerPoolFixture f;
        auto delivery = f.deliver_failing({oom(true, true)});
        ZEXPECT(delivery.sends == 1);
        ZEXPECT(delivery.charges == 1);
        ZEXPECT(!delivery.answered);
    }

    // Running beside other requests, a named allocation failure retries once;
    // a second named failure charges, while a clean retry charges nothing.
    {
        WorkerPoolFixture f;
        auto delivery = f.deliver_failing({oom(true, false)});
        ZEXPECT(delivery.sends == 2);
        ZEXPECT(delivery.charges == 0);
        ZEXPECT(delivery.answered);
    }
    {
        WorkerPoolFixture f;
        auto delivery = f.deliver_failing({oom(true, false), oom(true, false)});
        ZEXPECT(delivery.sends == 2);
        ZEXPECT(delivery.charges == 1);
        ZEXPECT(!delivery.answered);
    }

    // An earlier unrelated resend (e.g. worker_lost) does not turn a single
    // non-alone named allocation failure into a charge.
    {
        WorkerPoolFixture f;
        auto delivery = f.deliver_failing({
            protocol::Error{worker::dispatch_errc::worker_lost, "lost"},
            oom(true, false),
        });
        ZEXPECT(delivery.sends == 2);
        ZEXPECT(delivery.charges == 0);
        ZEXPECT(!delivery.answered);
    }

    // Another request's OOM or a pool memory kill (named = false) retries once
    // and never charges this request.
    {
        WorkerPoolFixture f;
        auto delivery = f.deliver_failing({oom(false, false), oom(false, false)});
        ZEXPECT(delivery.sends == 2);
        ZEXPECT(delivery.charges == 0);
        ZEXPECT(!delivery.answered);
    }

    // Background memory rejection neither retries nor charges a crash.
    {
        WorkerPoolFixture f;
        auto delivery = f.deliver_failing({
            protocol::Error{worker::dispatch_errc::insufficient_memory, "not enough memory"}
        });
        ZEXPECT(delivery.sends == 1);
        ZEXPECT(delivery.charges == 0);
        ZEXPECT(!delivery.answered);
    }
}

ZEST_CASE(DeliverWaitsForCapacity) {
    using worker::dispatch_errc::worker_unavailable;
    {
        // No slot will ever serve again: the request gives up.
        WorkerPoolFixture f;
        auto delivery = f.deliver_through({worker_unavailable});
        ZEXPECT(delivery.sends == 1);
        ZEXPECT(!delivery.answered);
    }
    // A serving slot: capacity windows are waited out, not counted as
    // resends.
    WorkerPoolFixture f;
    f.add_stateful(true);
    auto delivery = f.deliver_through({worker_unavailable, worker_unavailable});
    ZEXPECT(delivery.sends == 3);
    ZEXPECT(delivery.charges == 0);
    ZEXPECT(delivery.answered);
}

ZEST_CASE(BackoffDelaySchedule) {
    WorkerPoolFixture f;
    using ms = chrono::milliseconds;
    // First crash respawns immediately; later ones back off exponentially,
    // capped so a long streak cannot produce absurd delays.
    ZEXPECT(f.backoff_delay(0) == ms(0));
    ZEXPECT(f.backoff_delay(1) == ms(0));
    ZEXPECT(f.backoff_delay(2) == ms(500));
    ZEXPECT(f.backoff_delay(3) == ms(1000));
    ZEXPECT(f.backoff_delay(4) == ms(2000));
    ZEXPECT(f.backoff_delay(10) == ms(8000));
}

ZEST_CASE(MarkDeadRemovesSlot) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    ZASSERT(request->slot == 0u);

    f.mark_dead(0);

    ZEXPECT(f.state(0) == WorkerPoolFixture::SlotState::Dying);
    ZEXPECT(f.generation(0) == 1u);
    ZEXPECT(f.running_on(0) == 0u);
    // The dying slot still counts as future capacity (its result is
    // pending), but is not schedulable: the next request goes elsewhere.
    ZEXPECT(f.capacity() == 2u);
    ZEXPECT(f.submit(worker::Priority::Low)->slot == 1u);

    // Idempotent: a second mark (e.g. the monitor's) is a no-op.
    f.mark_dead(0);
    ZEXPECT(f.generation(0) == 1u);
}

ZEST_CASE(EndAfterCrash) {
    WorkerPoolFixture f;
    f.add_stateless();
    auto request = f.submit(worker::Priority::Low);
    f.simulate_crash(0, false);
    // The scheduler forgot the request with its worker: its end, as its
    // sender unwinds, changes nothing.
    ZEXPECT(request->finish() == 0u);
    ZEXPECT(f.running_on(0) == 0u);
}

ZEST_CASE(StatefulCrashClearsOwnership) {
    WorkerPoolFixture f;
    f.add_stateful(true, 0);
    f.add_stateful(true, 0);
    f.assign_worker(10);
    f.assign_worker(20);
    f.assign_worker(30);

    auto idx0 = f.worker_of(10);
    auto other_idx = idx0 == 0 ? 1u : 0u;
    auto other_owned_before = f.documents_on(other_idx);

    f.simulate_crash(idx0, true);

    ZEXPECT(!f.assigned(10));
    ZEXPECT(f.documents_on(idx0) == 0u);
    ZEXPECT(f.documents_on(other_idx) == other_owned_before);
}

ZEST_CASE(IdleStatelessCrash) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();

    f.simulate_crash(0, false);

    ZEXPECT(f.pool.schedulable_stateless() == 1u);
    ZEXPECT(!f.worker_alive(0));
}

ZEST_CASE(RapidCrashSequence) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    f.add_stateless();
    auto first = f.submit(worker::Priority::Low);
    auto second = f.submit(worker::Priority::Low);

    f.simulate_crash(0, false);
    f.simulate_crash(1, false);
    f.simulate_crash(2, false);

    ZEXPECT(f.pool.schedulable_stateless() == 0u);
    ZEXPECT(f.crashes() == 3u);
}

ZEST_CASE(GivenUpPoolFails) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.set_max_crash_streak(0);

    f.simulate_crash(0, false);
    ZEXPECT(f.capacity() == 0u);

    std::optional<protocol::integer> code;
    f.run([&]() -> async::task<> {
        auto result = co_await f.pool.send_stateless(f.index_params());
        ZASSERT(!result.has_value());
        code = result.error().code;
    });
    ZEXPECT(code == worker::dispatch_errc::worker_unavailable);
}

ZEST_CASE(GiveUpWakesQueued) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.set_max_crash_streak(0);
    auto running = f.submit(worker::Priority::High);
    auto queued = f.submit(worker::Priority::High);
    ZASSERT(!queued->ready.is_set());

    f.simulate_crash(0, false);

    // The last slot gave up: the request learns it can never run.
    ZEXPECT(queued->ready.is_set());
    ZEXPECT(!queued->slot.has_value());
}

ZEST_CASE(LastSlotWarnsUser) {
    // The user hears of an outage once no slot of its kind is left, and
    // which features wait for it.
    WorkerPoolFixture f;
    f.add_stateless();
    f.add_stateless();
    f.add_stateful();
    f.set_max_crash_streak(0);

    f.simulate_crash(0, false);
    ZEXPECT(f.anomalies.guidance().empty());
    f.simulate_crash(1, false);
    std::string background =
        "clice's background workers keep crashing and are stopped for 30 seconds: completion, "
        "signature help, formatting and indexing wait until then. This is a bug in clice: please "
        "report it at https://github.com/clice-io/clice/issues, with the crash reports from "
        "clice's log";
    ZEXPECT(f.anomalies.guidance() == std::vector{background});

    f.simulate_crash(0, true);
    std::string open_files =
        "clice's workers for open files keep crashing and are stopped for 30 seconds: compiles "
        "of the open files wait until then. This is a bug in clice: please report it at "
        "https://github.com/clice-io/clice/issues, with the crash reports from clice's log";
    ZEXPECT(f.anomalies.guidance() == std::vector{background, open_files});
}

ZEST_CASE(CrashBudgetBoundary) {
    WorkerPoolFixture f;
    f.add_stateless();
    f.set_max_crash_streak(3);
    f.set_crash_streak(0, false, 2);

    // Exactly at the budget: the streak reaches 3 == max, still restarts.
    ZEXPECT(f.simulate_crash(0, false));
    ZEXPECT(f.crash_streak(0) == 3u);

    // One past the budget: give up.
    ZEXPECT(!f.simulate_crash(0, false));
    ZEXPECT(f.state(0) == WorkerPoolFixture::SlotState::GivenUp);
}

ZEST_CASE(StatefulDyingUnavailable) {
    // A request arriving in the restart window never reaches a worker: the
    // death freed its document. A query finds its AST gone with the worker,
    // and a compile, with no other worker alive, finds no worker — no death
    // for crash accounting to read either way.
    WorkerPoolFixture f;
    f.add_stateful();
    f.assign_worker(7);
    f.compiled(7);
    f.mark_dead(0, true);

    bool done = false;
    f.run([&]() -> async::task<> {
        auto query = co_await f.pool.send_stateful(7, worker::DocumentLinkParams{"/x.cpp"});
        ZASSERT(!query.has_value());
        ZEXPECT(query.error().code == worker::dispatch_errc::worker_lost);
        auto compile = co_await f.pool.send_stateful(7, worker::CompileParams{.path = "/x.cpp"});
        ZASSERT(!compile.has_value());
        ZEXPECT(compile.error().code == worker::dispatch_errc::worker_unavailable);
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(DyingSlotKeepsWaiters) {
    // A slot marked dead but without a result still counts as future
    // capacity: a queued request keeps waiting for the respawn instead of
    // failing out.
    WorkerPoolFixture f;
    f.add_stateless();
    auto running = f.submit(worker::Priority::High);
    auto queued = f.submit(worker::Priority::High);

    f.mark_dead(0);
    ZEXPECT(!queued->ready.is_set());
    f.respawn(0);
    ZEXPECT(queued->slot == 0u);
}

};  // ZEST_SUITE(WorkerPoolCrash)

ZEST_SUITE(WorkerPoolIntegration) {

#ifndef _WIN32
ZEST_CASE(StopReapsWorkers) {
    // stop() returns once every worker has exited and been reaped: a stop
    // that let go of the exit observers would return with them running.
    WorkerPoolFixture f;
    std::vector<int> errors;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));
        std::vector<int> pids = {f.worker_pid(0), f.worker_pid(1)};
        co_await f.stop();
        for(auto pid: pids) {
            errors.push_back(::kill(pid, 0) == 0 ? 0 : errno);
        }
    });
    ZEXPECT(errors == std::vector<int>{ESRCH, ESRCH});
}
#endif

ZEST_CASE(StoppedPoolChargesNothing) {
    // A stopped pool's stateful workers are still Alive with their links
    // closed: a request routed to one would die nameless on every attempt
    // and be charged with killing its worker.
    WorkerPoolFixture f;
    int charges = 0;
    std::optional<protocol::integer> code;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(0, 2));
        co_await f.stop();
        auto result = co_await deliver(
            f.pool,
            true,
            [&] { return f.pool.send_stateful(7, worker::DocumentLinkParams{"/x.cpp"}); },
            [&](const ipc::Error&) { charges += 1; });
        ZASSERT(!result.has_value());
        code = result.error().code;
    });
    ZEXPECT(charges == 0);
    ZEXPECT(code == worker::dispatch_errc::worker_unavailable);
}

ZEST_CASE(PeakReachesSender) {
    WorkerPoolFixture f;
    std::uint64_t reached = 0;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));
        auto result = co_await f.pool.send_stateless(f.index_params(), {.reached = &reached});
        ZEXPECT(result);
        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
    ZEXPECT(reached > 0u);
}

ZEST_CASE(StatefulTimedFromStart) {
    // A stateful build's deadline runs from the start its worker reports:
    // once its work is under way and overdue, the worker is killed.
    WorkerPoolFixture f;
    f.set_deadlines(chrono::minutes(1), chrono::minutes(2));
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 1));

        worker::CompileParams params;
        params.path = f.unit;
        params.version = 1;
        params.bytes = "int x = 1;\n";
        params.directory = "/tmp";
        params.arguments = make_args(f.unit);
        auto gate = f.gate(params);

        std::optional<protocol::integer> code;
        auto sender = [&]() -> async::task<> {
            auto result = co_await f.pool.send_stateful(7, params);
            ZASSERT(!result.has_value());
            code = result.error().code;
        };
        auto driver = [&]() -> async::task<> {
            co_await parked(f.hooks, gate);
            // The pool looks a moment past the deadline.
            f.sample(1ull << 40, 0, chrono::minutes(1) + chrono::milliseconds(1));
            ZEXPECT(f.state(0, true) == WorkerPoolFixture::SlotState::Dying);
            f.hooks.release(gate);
        };
        co_await async::when_all(sender(), driver());
        ZEXPECT(code == worker::dispatch_errc::worker_crashed);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(AdvisoryCancelCooperates) {
    // s#1: an advisory-token fire mid-build cancels the request over
    // IPC. The sender keeps awaiting the real reply — the slot
    // frees only once the worker is actually idle — and the result is
    // classified as a cancellation, with the worker healthy afterwards.
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));

        auto params = f.index_params();

        async::cancellation_source advisory;
        bool cancelled = false;
        auto gate = f.gate(params);
        auto sender = [&]() -> async::task<> {
            auto result = co_await f.pool.send_stateless(params, {.cancel = advisory.token()});
            cancelled =
                !result.has_value() && result.error().code == worker::dispatch_errc::cancelled;
        };
        // The build is under way in the worker when the token fires.
        auto driver = [&]() -> async::task<> {
            co_await parked(f.hooks, gate);
            advisory.cancel();
            f.hooks.release(gate);
        };
        co_await async::when_all(sender(), driver());
        ZEXPECT(cancelled);

        // The worker replied and survived: the same slot serves the next
        // request.
        auto result = co_await f.pool.send_stateless(params);
        ZEXPECT(result);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(CrashAndRestart) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));

        auto pid = f.worker_pid(0);
        ZEXPECT(pid > 0);

        f.kill_worker(0);
        co_await f.exited(0);
        co_await f.serves(0);
        ZEXPECT(f.worker_pid(0) != pid);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(GivenUpSlotRevives) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));
        f.set_max_crash_streak(0);

        // The very first crash exceeds the zero budget: the slot dies...
        co_await f.kill_running_worker();
        ZEXPECT(f.slot_given_up(0));

        // ...and is revived with a fresh budget after the cooldown: the
        // pool never stays at zero workers forever.
        f.cooldown_over(0);
        co_await f.serves(0);
        ZEXPECT(f.crash_streak(0) == 0u);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(RevivalGivesNothingBack) {
    // A revived slot starts a fresh budget: a death counted before the
    // revival, found later to be its request's doing, has nothing to give
    // back.
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));
        f.set_max_crash_streak(0);

        co_await f.kill_running_worker();
        ZEXPECT(f.slot_given_up(0));
        f.cooldown_over(0);
        co_await f.serves(0);

        f.pool.exempt_death(ipc::Error{worker::dispatch_errc::worker_died,
                                       "killed",
                                       worker::death_identity(0, 0, false)});
        ZEXPECT(f.crash_streak(0) == 0u);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(StartsItsFloor) {
    // The pool starts the floor of its stateless workers, and idle
    // scale-down keeps them.
    WorkerPoolFixture f;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(4, 0));
        ZEXPECT(f.stateless_count() == 4u);
        for(std::size_t idx = 0; idx < 4; idx += 1) {
            co_await f.serves(idx);
        }
        f.sample(1ull << 40, 0, WorkerScheduler::idle_scale_down);
        for(std::size_t idx = 0; idx < 4; idx += 1) {
            ZEXPECT(f.state(idx) == WorkerPoolFixture::SlotState::Alive);
            ZEXPECT(!f.scaling_down(idx));
        }
        co_await f.stop();
    });
}

ZEST_CASE(StartsBelowBackgroundJobs) {
    // The background jobs the pool may run at once do not start workers:
    // only the floor does.
    WorkerPoolFixture f;
    f.run([&]() -> async::task<> {
        auto options = worker_options(f.tmp, 4, 0);
        options.min_stateless = 1;
        ZASSERT(f.pool.start(options));
        ZEXPECT(f.stateless_count() == 1u);
        co_await f.stop();
    });
}

#ifdef __linux__
ZEST_CASE(IdleKeepsSessionScore) {
    auto score = [](llvm::StringRef pid) {
        std::string text;
        if(fs::read_file(text, "/proc/" + pid.str() + "/oom_score_adj")) {
            return std::string();
        }
        return llvm::StringRef(text).trim().str();
    };
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));
        // An idle worker ranks like the master for the OOM killer, never
        // ahead of everything else on the machine (#773).
        auto own = score("self");
        ZASSERT(!own.empty());
        ZEXPECT(score(std::to_string(f.worker_pid(0))) == own);
        ZEXPECT(score(std::to_string(f.worker_pid(1))) == own);
        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(BusyRanksAboveMaster) {
    auto score = [](const std::string& pid) {
        std::string text;
        int value = -2000;
        if(fs::read_file(text, "/proc/" + pid + "/oom_score_adj") ||
           llvm::StringRef(text).trim().getAsInteger(10, value)) {
            value = -2000;
        }
        return value;
    };
    WorkerPoolFixture f;
    auto worker_score = [&](std::size_t idx) {
        return score(std::to_string(f.worker_pid(idx)));
    };
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));
        auto own = score("self");
        ZASSERT(own != -2000);

        // Taking on work ranks a worker above the master at once, not only
        // from the next tick on.
        ZASSERT(own < 1000);
        auto request = f.submit(worker::Priority::High);
        ZASSERT(request->slot.has_value());
        auto idx = *request->slot;
        ZEXPECT(worker_score(idx) > own);

        // Against a limit so large the master's share rounds to nothing, a
        // worker holding work ranks just above the master; an idle one
        // stays level with it.
        constexpr std::uint64_t huge = 1ull << 50;
        f.tick_oom_scores(huge);
        ZEXPECT(worker_score(idx) == std::min(own + 2, 1000));
        ZEXPECT(worker_score(1 - idx) == own);

        // Done, it drops back at once.
        request.reset();
        ZEXPECT(worker_score(idx) == own);
        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}
#endif

ZEST_CASE(ScaleDownBlocksGrowth) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));
        f.set_max_stateless(2);
        f.set_scaling_down(0);

        // The worker scaling down still holds its process until the monitor
        // reaps it: a replacement now would run three processes against a
        // ceiling of two, worsening the pressure that scaled it down.
        f.scale_up();
        ZEXPECT(f.stateless_count() == 2u);
        ZEXPECT(f.state(1) == WorkerPoolFixture::SlotState::Alive);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(GivenUpWaitsCooldown) {
    // A given-up slot waits out its cooldown: a scale-up neither brings it
    // back early nor appends past the ceiling it still counts toward.
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));
        f.set_revive_after(chrono::minutes(10));
        f.set_max_crash_streak(0);
        co_await f.kill_running_worker();
        ZASSERT(f.slot_given_up(0));

        f.set_max_stateless(2);
        f.scale_up();
        ZEXPECT(f.stateless_count() == 2u);

        f.set_max_stateless(3);
        f.scale_up();
        ZEXPECT(f.stateless_count() == 3u);
        co_await f.serves(2);
        ZEXPECT(f.slot_given_up(0));

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(GrowthReusesScaledDown) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));
        f.scale_down(1);
        co_await f.exited(1);
        ZASSERT(f.slot_scaled_down(1));

        // The scaled-down slot is refilled instead of a third appended: a
        // scale-down/scale-up cycle must not grow the slot table.
        f.scale_up();
        ZEXPECT(f.stateless_count() == 2u);
        co_await f.serves(1);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(KilledIdleWorkerReturns) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));

        f.kill_worker(0);
        co_await f.exited(0);

        ZEXPECT(f.crashes() == 1u);
        // An idle worker's kill spends no crash budget.
        ZEXPECT(f.crash_streak(0) == 0u);
        co_await f.serves(0);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(CrashDuringRequest) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));

        // Kill both workers, then send without yielding: the dispatch goes
        // to a dead-but-not-yet-reaped slot, and the pool must report the
        // death instead of retrying internally — worker_died, since an
        // outside kill names no request.
        f.kill_worker(0);
        f.kill_worker(1);

        auto result = co_await f.pool.send_stateless(f.index_params());
        ZASSERT(!result.has_value());
        ZEXPECT(result.error().code == worker::dispatch_errc::worker_died);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(MemoryKillReportsMemory) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));

        std::optional<ipc::Error> error;
        async::task_group<> group;
        f.send_running(group, error);
        f.kill(0, false, scheduler::KillReason::Memory, {f.only_request()});
        co_await group.join();
        ZASSERT(error.has_value());
        ZEXPECT(error->code == worker::dispatch_errc::out_of_memory);
        ZASSERT(error->data.has_value());
        ZEXPECT((*error->data)["alone"].get_bool() == true);

        // A kill on purpose is not a crash: no report, and the worker comes
        // back with an untouched budget.
        ZEXPECT(f.crashes() == 0u);
        co_await f.serves(0);
        ZEXPECT(f.crash_streak(0) == 0u);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(MemoryKillBeatsCancel) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 0));

        async::cancellation_source source;
        std::optional<ipc::Error> error;
        async::task_group<> group;
        f.send_running(group, error, {.cancel = source.token()});
        // A memory kill arriving before the cancelled request stopped is
        // reported as such: its sender learns what the request reached.
        source.cancel();
        f.kill(0, false, scheduler::KillReason::Memory, {f.only_request()});
        co_await group.join();
        ZASSERT(error.has_value());
        ZEXPECT(error->code == worker::dispatch_errc::out_of_memory);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(CancelledCrashEndsSlot) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));

        std::optional<ipc::Error> error;
        async::task_group<> group;
        f.send_running(group, error);

        // A cooperative cancel whose victim then dies on its own inside the
        // grace window: the request still classifies as cancelled, but the
        // slot must be declared dead with it — released as Alive it would
        // take the next dispatch before the monitor observes the exit. The
        // generation bump is the evidence of the death that survives an
        // instant respawn.
        auto gen = f.generation(0);
        f.cancel(f.only_request());
        f.kill_worker(0);
        co_await group.join();
        ZASSERT(error.has_value());
        ZEXPECT(error->code == worker::dispatch_errc::cancelled);
        ZEXPECT(f.generation(0) != gen);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

#ifndef _WIN32
ZEST_CASE(LinkEndMarksDead) {
    // A worker whose link ends is dead before its exit is observed: a
    // request dispatched to it meanwhile would die nameless. A stopped
    // worker cannot exit at all.
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));
        auto gen = f.generation(0);
        f.kill_worker(0, SIGSTOP);
        f.close_link(0);
        co_await f.exited(0);
        ZEXPECT(f.generation(0) != gen);
        co_await f.serves(0);
        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}
#endif

ZEST_CASE(SampleReadsWorkers) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(2, 1));
        f.sample_pool();
        ZEXPECT(f.memory(0, false) > 0u);
        ZEXPECT(f.memory(1, false) > 0u);
        ZEXPECT(f.memory(0, true) > 0u);
        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(MemoryFollowsRequests) {
    // A worker gives back what its request freed: one that kept it would
    // hold the high-water mark of its biggest request while idle. Its next
    // request reuses what the first freed: a worker's memory that missed
    // reused pages would read it as a small unit.
    WorkerPoolFixture f;
    auto src = big_unit(f.tmp);
    std::uint64_t before = 0;
    std::uint64_t first = 0;
    [[maybe_unused]] std::uint64_t idle = 0;
    std::uint64_t second = 0;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));
        f.sample_pool();
        before = f.memory(0, false);
        first = co_await f.index_sampled(src);
        f.sample_pool();
        idle = f.memory(0, false);
        second = co_await f.index_sampled(src);
        co_await f.stop();
    });
    ZEXPECT(first > before + 128 * MiB);
    // ASan's allocator keeps what is freed in its quarantine; the release
    // build's allocators are the ones that must give it back.
#if !__has_feature(address_sanitizer)
    ZEXPECT(idle < before + 64 * MiB);
#endif
    ZEXPECT(second > before + 128 * MiB);
}

ZEST_CASE(MemoryRejectFailsBackgroundRequest) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        f.add_stateless(true);
        f.sample(200 * MiB);

        std::optional<ipc::Error> error;
        auto send = [](WorkerPoolFixture& fixture,
                       std::optional<ipc::Error>& out) -> async::task<> {
            auto reply = co_await fixture.pool.send_stateless(fixture.index_params(),
                                                              {.priority = worker::Priority::Low});
            if(!reply) {
                out = reply.error();
            }
        };
        async::task_group<> group;
        group.spawn(send(f, error));
        co_await async::yield();
        ZEXPECT(!error.has_value());

        f.sample(200 * MiB, 0, WorkerScheduler::memory_wait_limit + chrono::seconds(1));
        co_await group.join();
        ZASSERT(error.has_value());
        ZEXPECT(error->code == worker::dispatch_errc::insufficient_memory);
        ZEXPECT(error->message.contains("200 MiB available"));
        done = true;
    });
    ZEXPECT(done);
}

ZEST_CASE(RaisedRequestSurvivesMemoryReject) {
    WorkerPoolFixture f;
    bool done = false;
    f.run([&]() -> async::task<> {
        ZASSERT(f.start(1, 0));
        f.sample(200 * MiB);

        Signal<> raised;
        bool succeeded = false;
        auto send = [](WorkerPoolFixture& fixture, Signal<>& raise, bool& ok) -> async::task<> {
            auto reply = co_await fixture.pool.send_stateless(
                fixture.index_params(),
                {.priority = worker::Priority::Low, .raised = &raise});
            ok = reply.has_value();
        };
        async::task_group<> group;
        group.spawn(send(f, raised, succeeded));
        co_await async::yield();

        // Reject first, then raise before the suspended coroutine resumes:
        // foreground work must still run rather than failing for memory.
        f.sample(200 * MiB, 0, WorkerScheduler::memory_wait_limit + chrono::seconds(1));
        raised.emit();
        co_await group.join();
        ZEXPECT(succeeded);

        co_await f.stop();
        done = true;
    });
    ZEXPECT(done);
}

};  // ZEST_SUITE(WorkerPoolIntegration)

}  // namespace

}  // namespace clice::testing
