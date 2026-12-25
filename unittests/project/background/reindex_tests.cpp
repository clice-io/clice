module clice;

import :project.background;
import :unittests.utils.indexer_fixture;
import :unittests.utils;

namespace clice::testing {
namespace {

using Decision = ReindexQueue::FailureDecision;
using Failure = ReindexQueue::Failure;
using Finish = ReindexQueue::FinishOutcome;

/// The take/finish contract and ordering in isolation: pending work is
/// distinct from the immutable dispatched snapshot, flight-time recordings
/// book follow-up pending work without mutating the dispatch, completion and
/// failure match the active dispatch identity, and passes operate on a
/// snapshot of live pending files.
ZEST_SUITE(ReindexQueue) {

constexpr static unsigned budget = 3;

clice::ReindexQueue queue{budget};

/// Take the next place as a dispatch does, in a pass of its own.
std::optional<clice::ReindexQueue::TakenReindex> take() {
    queue.begin_pass([](Fid) { return false; });
    auto taken = queue.take_next();
    queue.end_pass();
    return taken;
}

/// The files of the places not taken yet, in their order, taking them.
std::vector<Fid> drain() {
    std::vector<Fid> order;
    queue.begin_pass([](Fid) { return false; });
    while(auto taken = queue.take_next()) {
        order.push_back(taken->id);
        queue.finish(*taken);
    }
    queue.end_pass();
    return order;
}

ZEST_CASE(RebuildAbsorbsQueued) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    queue.record(Fid{1}, ReindexKind::Check);
    ZEXPECT(queue.queued() == 1u);
    ZEXPECT(IndexerFixture::pending_kind(queue, Fid{1}) == ReindexKind::Rebuild);

    queue.record(Fid{1}, ReindexKind::Rebuild);
    ZEXPECT(queue.queued() == 1u);
    ZEXPECT(IndexerFixture::pending_kind(queue, Fid{1}) == ReindexKind::Rebuild);
}

ZEST_CASE(CommandSupersedesDispatch) {
    queue.record(Fid{1}, ReindexKind::Command);
    auto first = take();
    ZASSERT(first);
    queue.record(Fid{1}, ReindexKind::Command);
    queue.record(Fid{1}, ReindexKind::Check);
    ZEXPECT(queue.outdated(*first));
    ZEXPECT(queue.on_dispatch_failure(*first, Failure::Lost).decision == Decision::Outdated);
    ZEXPECT(IndexerFixture::pending_kind(queue, Fid{1}) == ReindexKind::Rebuild);
}

ZEST_CASE(CommandKeepsRebuild) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    queue.record(Fid{1}, ReindexKind::Command);
    auto first = take();
    ZASSERT(first);
    ZEXPECT(first->work.kind == ReindexKind::Rebuild);
    queue.record(Fid{1}, ReindexKind::Command);
    ZEXPECT(queue.outdated(*first));
    ZEXPECT(queue.finish(*first) == Finish::Superseded);
    ZEXPECT(IndexerFixture::pending_kind(queue, Fid{1}) == ReindexKind::Rebuild);
}

ZEST_CASE(DispatchedAndPendingCoexist) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto taken = take();
    ZASSERT(taken);
    ZEXPECT(taken->work.kind == ReindexKind::Rebuild);
    ZEXPECT(queue.in_flight(Fid{1}).has_value());
    ZEXPECT(!queue.queued(Fid{1}));
    ZEXPECT(queue.queued() == 0u);

    // A flight-time Check queues fresh pending work without altering the
    // dispatched snapshot or clearing in_flight().
    queue.record(Fid{1}, ReindexKind::Check);
    ZEXPECT(queue.queued() == 1u);
    ZEXPECT(queue.queued(Fid{1}));
    ZEXPECT(queue.in_flight(Fid{1}).has_value());
    ZEXPECT(queue.in_flight(Fid{1})->work.kind == ReindexKind::Rebuild);
    ZEXPECT(IndexerFixture::pending_kind(queue, Fid{1}) == ReindexKind::Check);
}

ZEST_CASE(FinishSparesNewerReindex) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto old_taken = take();
    ZASSERT(old_taken);
    queue.record(Fid{1}, ReindexKind::Rebuild);

    ZEXPECT(queue.finish(*old_taken) == Finish::Superseded);
    ZEXPECT(!queue.in_flight(Fid{1}).has_value());
    ZEXPECT(queue.queued(Fid{1}));

    auto fresh = take();
    ZASSERT(fresh);
    ZEXPECT(queue.finish(*fresh) == Finish::Finished);
    ZEXPECT(!queue.contains(Fid{1}));
    ZEXPECT(queue.queued() == 0u);
}

ZEST_CASE(CheckNeverOutdates) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto taken = take();
    ZASSERT(taken);
    ZEXPECT(!queue.outdated(*taken));

    queue.record(Fid{1}, ReindexKind::Check);
    ZEXPECT(!queue.outdated(*taken));

    queue.record(Fid{1}, ReindexKind::Rebuild);
    ZEXPECT(queue.outdated(*taken));

    queue.clear(Fid{1});
    ZEXPECT(queue.outdated(*taken));
}

ZEST_CASE(OutdatedFailureSpendsNothing) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto stale = take();
    ZASSERT(stale);
    queue.record(Fid{1}, ReindexKind::Rebuild);

    auto stale_res = queue.on_dispatch_failure(*stale, Failure::Lost);
    ZEXPECT(stale_res.decision == Decision::Outdated);
    ZEXPECT(stale_res.wake_through == stale->seq);
    ZEXPECT(queue.queued() == 1u);
    ZEXPECT(!queue.in_flight(Fid{1}).has_value());

    // The fresh reindex still has the full budget: `budget` lost runs
    // requeue before the next one abandons.
    for(unsigned i = 0; i < budget; i += 1) {
        auto taken = take();
        ZASSERT(taken);
        ZEXPECT(queue.on_dispatch_failure(*taken, Failure::Lost).decision == Decision::Requeued);
        ZEXPECT(queue.queued() == 1u);
    }
    auto last = take();
    ZASSERT(last);
    ZEXPECT(queue.on_dispatch_failure(*last, Failure::Lost).decision == Decision::GaveUp);
    ZEXPECT(!queue.contains(Fid{1}));
    ZEXPECT(queue.queued() == 0u);
}

ZEST_CASE(PreemptionNeedsNoBudget) {
    queue.record(Fid{1}, ReindexKind::Check);
    for(int i = 0; i < 10; i += 1) {
        auto taken = take();
        ZASSERT(taken);
        ZEXPECT(queue.on_dispatch_failure(*taken, Failure::Preempted).decision ==
                Decision::Requeued);
    }
}

ZEST_CASE(RequeuePreservesRebuildAfterDuplicateCheck) {
    // Both Lost and Preempted must restore Rebuild from the taken snapshot
    // even when a pre-dispatch Check advanced seq past content_seq and a
    // flight-time Check queued weaker follow-up work.
    for(auto failure: {Failure::Lost, Failure::Preempted}) {
        clice::ReindexQueue q{budget};
        q.record(Fid{1}, ReindexKind::Rebuild);
        q.record(Fid{1}, ReindexKind::Check);
        ZEXPECT(IndexerFixture::pending_kind(q, Fid{1}) == ReindexKind::Rebuild);

        q.begin_pass([](Fid) { return false; });
        auto taken = q.take_next();
        q.end_pass();
        ZASSERT(taken);
        ZEXPECT(taken->work.kind == ReindexKind::Rebuild);

        q.record(Fid{1}, ReindexKind::Check);
        ZEXPECT(IndexerFixture::pending_kind(q, Fid{1}) == ReindexKind::Check);

        auto res = q.on_dispatch_failure(*taken, failure);
        ZEXPECT(res.decision == Decision::Requeued);
        ZEXPECT(res.wake_through == taken->seq);
        ZEXPECT(IndexerFixture::pending_kind(q, Fid{1}) == ReindexKind::Rebuild);
        ZEXPECT(q.queued() == 1u);
    }
}

ZEST_CASE(DiagnosticsIsolatedOnSuccessAndMergedOnRetry) {
    // Success consumes the dispatched diagnostics flag; a flight-time
    // non-diagnostics successor does not inherit it.
    queue.record(Fid{1}, ReindexKind::Check, /*diagnostics=*/true);
    auto first = take();
    ZASSERT(first);
    ZEXPECT(first->work.diagnostics);
    queue.record(Fid{1}, ReindexKind::Check, /*diagnostics=*/false);
    ZEXPECT(!IndexerFixture::pending_work(queue, Fid{1})->diagnostics);
    ZEXPECT(queue.finish(*first) == Finish::Superseded);

    auto second = take();
    ZASSERT(second);
    ZEXPECT(!second->work.diagnostics);
    ZEXPECT(queue.finish(*second) == Finish::Finished);

    // Recoverable failure merges the dispatched diagnostics flag back into a
    // non-diagnostics successor so the skipped-body diagnostics are not lost.
    queue.record(Fid{2}, ReindexKind::Check, /*diagnostics=*/true);
    auto retried = take();
    ZASSERT(retried);
    ZEXPECT(retried->work.diagnostics);
    queue.record(Fid{2}, ReindexKind::Check, /*diagnostics=*/false);
    ZEXPECT(!IndexerFixture::pending_work(queue, Fid{2})->diagnostics);

    ZEXPECT(queue.on_dispatch_failure(*retried, Failure::Preempted).decision == Decision::Requeued);
    ZEXPECT(IndexerFixture::pending_work(queue, Fid{2})->diagnostics);
}

ZEST_CASE(ClearRecreateRejectsStaleDispatch) {
    // Clearing while in flight and recreating with Check initializes
    // content_seq = 0; dispatch-identity matching ensures the old attempt can
    // neither commit, finish, nor fail/spend budget on the recreated entry.
    for(auto failure: {Failure::Lost, Failure::Crashed, Failure::Preempted}) {
        clice::ReindexQueue q{budget};
        q.record(Fid{1}, ReindexKind::Rebuild);
        q.begin_pass([](Fid) { return false; });
        auto stale = q.take_next();
        q.end_pass();
        ZASSERT(stale);

        q.clear(Fid{1});
        q.record(Fid{1}, ReindexKind::Check);
        auto fresh_seq = q.latest_seq(Fid{1});
        ZASSERT(fresh_seq);

        ZEXPECT(q.outdated(*stale));
        ZEXPECT(q.finish(*stale) == Finish::Dropped);
        auto res = q.on_dispatch_failure(*stale, failure);
        ZEXPECT(res.decision == Decision::Dropped);
        ZEXPECT(q.queued(Fid{1}));
        ZEXPECT(q.queued() == 1u);
        ZEXPECT(q.latest_seq(Fid{1}) == fresh_seq);
        ZEXPECT(IndexerFixture::pending_kind(q, Fid{1}) == ReindexKind::Check);
    }
}

ZEST_CASE(RetryPreservesContentSeqAndLaterRebuildOutdatesIt) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto first = take();
    ZASSERT(first);
    queue.record(Fid{1}, ReindexKind::Check);

    ZEXPECT(queue.on_dispatch_failure(*first, Failure::Lost).decision == Decision::Requeued);
    auto retried = take();
    ZASSERT(retried);
    ZEXPECT(retried->work.kind == ReindexKind::Rebuild);
    ZEXPECT(!queue.outdated(*retried));

    // A later Rebuild outdates the retry and resets the retry budget.
    queue.record(Fid{1}, ReindexKind::Rebuild);
    ZEXPECT(queue.outdated(*retried));
    ZEXPECT(queue.on_dispatch_failure(*retried, Failure::Lost).decision == Decision::Outdated);

    for(unsigned i = 0; i < budget; i += 1) {
        auto attempt = take();
        ZASSERT(attempt);
        ZEXPECT(queue.on_dispatch_failure(*attempt, Failure::Lost).decision == Decision::Requeued);
    }
    auto terminal = take();
    ZASSERT(terminal);
    ZEXPECT(queue.on_dispatch_failure(*terminal, Failure::Lost).decision == Decision::GaveUp);
}

ZEST_CASE(GaveUpWakeThroughCoversDiscardedFollowUp) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto taken = take();
    ZASSERT(taken);
    queue.record(Fid{1}, ReindexKind::Check);
    auto follow_seq = queue.latest_seq(Fid{1});
    ZASSERT(follow_seq);
    ZEXPECT(*follow_seq > taken->seq);

    auto res = queue.on_dispatch_failure(*taken, Failure::Crashed);
    ZEXPECT(res.decision == Decision::GaveUp);
    ZEXPECT(res.wake_through == *follow_seq);
    ZEXPECT(!queue.contains(Fid{1}));
    ZEXPECT(queue.queued() == 0u);
}

ZEST_CASE(FinishSupersededPreservesDiagnostics) {
    // A diagnostics-producing dispatch superseded by a plain Check must carry
    // the diagnostics requirement forward when its own diagnostics are
    // discarded so the successor cannot skip via index_holds().
    queue.record(Fid{1}, ReindexKind::Check, /*diagnostics=*/true);
    auto taken = take();
    ZASSERT(taken);
    ZEXPECT(taken->work.diagnostics);

    queue.record(Fid{1}, ReindexKind::Check, /*diagnostics=*/false);
    auto pending = IndexerFixture::pending_work(queue, Fid{1});
    ZASSERT(pending);
    ZEXPECT(!pending->diagnostics);

    ZEXPECT(queue.finish(*taken, /*preserve_diagnostics=*/true) == Finish::Superseded);
    pending = IndexerFixture::pending_work(queue, Fid{1});
    ZASSERT(pending);
    ZEXPECT(pending->kind == ReindexKind::Check);
    ZEXPECT(pending->diagnostics);

    // Without preserve_diagnostics, a plain Check successor stays false.
    auto second = take();
    ZASSERT(second);
    ZEXPECT(second->work.diagnostics);
    queue.record(Fid{1}, ReindexKind::Check, /*diagnostics=*/false);
    ZEXPECT(queue.finish(*second, /*preserve_diagnostics=*/false) == Finish::Superseded);
    pending = IndexerFixture::pending_work(queue, Fid{1});
    ZASSERT(pending);
    ZEXPECT(!pending->diagnostics);
}

ZEST_CASE(OwnCrashGivesUp) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto taken = take();
    ZASSERT(taken);
    ZEXPECT(queue.on_dispatch_failure(*taken, Failure::Crashed).decision == Decision::GaveUp);
    ZEXPECT(!queue.contains(Fid{1}));
}

ZEST_CASE(ClearedEntryDrops) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    auto taken = take();
    ZASSERT(taken);
    queue.clear(Fid{1});
    ZEXPECT(queue.on_dispatch_failure(*taken, Failure::Lost).decision == Decision::Dropped);
    ZEXPECT(!queue.contains(Fid{1}));
}

ZEST_CASE(ClearedPlaceReused) {
    // Before a pass: clear then recreate reuses the physical slot.
    queue.record(Fid{1}, ReindexKind::Rebuild);
    queue.clear(Fid{1});
    ZEXPECT(queue.queued() == 0u);
    queue.record(Fid{1}, ReindexKind::Rebuild);
    ZEXPECT(queue.queued() == 1u);
    ZEXPECT(take().has_value());
    ZEXPECT(queue.queued() == 0u);

    // Mid-pass: clear then recreate before take_next consumes the slot also
    // dispatches the file once, not twice.
    queue.record(Fid{2}, ReindexKind::Check);
    queue.record(Fid{3}, ReindexKind::Check);
    ZEXPECT(queue.begin_pass([](Fid) { return false; }) == 2u);
    queue.clear(Fid{3});
    ZEXPECT(queue.queued() == 1u);
    queue.record(Fid{3}, ReindexKind::Rebuild);
    ZEXPECT(queue.queued() == 2u);

    std::vector<Fid> order;
    while(auto next = queue.take_next()) {
        order.push_back(next->id);
        queue.finish(*next);
    }
    queue.end_pass();
    ZEXPECT(order == std::vector<Fid>{Fid{2}, Fid{3}});
    ZEXPECT(queue.queued() == 0u);
}

ZEST_CASE(ClearedPlaceSkippedAndCompacted) {
    queue.record(Fid{1}, ReindexKind::Rebuild);
    queue.record(Fid{2}, ReindexKind::Rebuild);
    queue.clear(Fid{1});
    ZEXPECT(queue.queued() == 1u);
    ZEXPECT(queue.begin_pass([](Fid) { return false; }) == 1u);
    auto taken = queue.take_next();
    ZASSERT(taken);
    ZEXPECT(taken->id == Fid{2});
    queue.finish(*taken);
    ZEXPECT(!queue.take_next());
    queue.end_pass();
    ZEXPECT(queue.queued() == 0u);
}

ZEST_CASE(PassTakesItsPlaces) {
    queue.record(Fid{1}, ReindexKind::Check);
    queue.record(Fid{2}, ReindexKind::Check);
    queue.record(Fid{3}, ReindexKind::Check);
    ZEXPECT(queue.begin_pass([](Fid id) { return id == Fid{3}; }) == 3u);

    auto first = queue.take_next();
    ZASSERT(first);
    ZEXPECT(first->id == Fid{3});
    ZEXPECT(queue.on_dispatch_failure(*first, Failure::Preempted).decision == Decision::Requeued);
    queue.record(Fid{4}, ReindexKind::Check);

    std::vector<Fid> order;
    while(auto taken = queue.take_next()) {
        order.push_back(taken->id);
        queue.finish(*taken);
    }
    queue.end_pass();
    ZEXPECT(order == std::vector<Fid>{Fid{1}, Fid{2}});
    ZEXPECT(queue.queued() == 2u);
    ZEXPECT(drain() == std::vector<Fid>{Fid{3}, Fid{4}});
}

ZEST_CASE(MoveWithinRunningPass) {
    queue.record(Fid{1}, ReindexKind::Check);
    queue.record(Fid{2}, ReindexKind::Check);
    queue.record(Fid{3}, ReindexKind::Check);
    queue.begin_pass([](Fid) { return false; });
    auto taken = queue.take_next();
    ZASSERT(taken);
    queue.finish(*taken);

    queue.move_to_front(Fid{3});
    std::vector<Fid> order;
    while(auto next = queue.take_next()) {
        order.push_back(next->id);
        queue.finish(*next);
    }
    queue.end_pass();
    ZEXPECT(order == std::vector<Fid>{Fid{3}, Fid{2}});
}

ZEST_CASE(MoveSparesRunningPass) {
    queue.record(Fid{1}, ReindexKind::Check);
    queue.record(Fid{2}, ReindexKind::Check);
    queue.begin_pass([](Fid) { return false; });
    auto taken = queue.take_next();
    ZASSERT(taken);
    queue.record(Fid{3}, ReindexKind::Check);
    queue.record(Fid{1}, ReindexKind::Check);

    queue.move_to_front(Fid{1});
    queue.finish(*taken);
    auto rest = queue.take_next();
    ZASSERT(rest);
    ZEXPECT(rest->id == Fid{2});
    queue.finish(*rest);
    ZEXPECT(!queue.take_next());
    queue.end_pass();
    ZEXPECT(drain() == std::vector<Fid>{Fid{1}, Fid{3}});
}

ZEST_CASE(MoveSeveralInOrder) {
    for(auto id: {1u, 2u, 3u, 4u}) {
        queue.record(Fid{id}, ReindexKind::Check);
    }
    queue.begin_pass([](Fid) { return false; });
    auto taken = queue.take_next();
    ZASSERT(taken);
    queue.finish(*taken);
    queue.record(Fid{5}, ReindexKind::Check);
    queue.record(Fid{6}, ReindexKind::Check);

    queue.move_to_front({Fid{6}, Fid{4}, Fid{9}, Fid{3}});
    std::vector<Fid> order;
    while(auto next = queue.take_next()) {
        order.push_back(next->id);
        queue.finish(*next);
    }
    queue.end_pass();
    ZEXPECT(order == std::vector<Fid>{Fid{4}, Fid{3}, Fid{2}});
    ZEXPECT(drain() == std::vector<Fid>{Fid{6}, Fid{5}});
}

ZEST_CASE(MovedLeadNextPass) {
    for(auto id: {1u, 2u, 3u}) {
        queue.record(Fid{id}, ReindexKind::Check);
    }
    queue.move_to_front(Fid{3});
    queue.begin_pass([](Fid id) { return id == Fid{2}; });
    std::vector<Fid> order;
    while(auto next = queue.take_next()) {
        order.push_back(next->id);
        queue.finish(*next);
    }
    queue.end_pass();
    ZEXPECT(order == std::vector<Fid>{Fid{3}, Fid{2}, Fid{1}});
}

};  // ZEST_SUITE(ReindexQueue)

}  // namespace
}  // namespace clice::testing
