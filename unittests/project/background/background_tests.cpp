module clice;

import :index.project_index;
import :index.project_index.manifest;
import :project.background;
import :unittests.utils.cdb_helper;
import :unittests.utils.forwarding_database;
import :unittests.utils.index_internals;
import :unittests.utils.indexer_fixture;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.ids;
import :vfs.path;

namespace clice::testing {
namespace {

ZEST_SUITE(BackgroundIndexRequeue) {

ZEST_CASE(PreemptionKeepsBudget) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/a.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);

    // A preemption under memory pressure requeues without spending the
    // crash budget, no matter how often it repeats.
    for(unsigned i = 0; i < 2 * IndexerFixture::budget; i += 1) {
        auto taken = f.take();
        ZASSERT(taken);
        ZASSERT(f.fail(*taken, ReindexQueue::Failure::Preempted).decision ==
                IndexerFixture::Decision::Requeued);
    }
    ZASSERT(f.requeues(id) == 0u);
    ZASSERT(f.queue.queued(id));
}

ZEST_CASE(OwnCrashGivesUp) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/poison.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);
    auto taken = f.take();
    ZASSERT(taken);

    // The run named by its dying worker would crash the next one too: the
    // file waits for its content to change.
    ZASSERT(f.fail(*taken, ReindexQueue::Failure::Crashed).decision ==
            IndexerFixture::Decision::GaveUp);
    ZASSERT(!f.queue.contains(id));
}

ZEST_CASE(LostSpendsBudget) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/poison.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);

    for(unsigned i = 0; i < IndexerFixture::budget; i += 1) {
        auto taken = f.take();
        ZASSERT(taken);
        ZASSERT(f.fail(*taken, ReindexQueue::Failure::Lost).decision ==
                IndexerFixture::Decision::Requeued);
    }
    ZASSERT(f.requeues(id) == IndexerFixture::budget);

    // A preemption still requeues a file whose budget is spent: dropping
    // it would erase the pending state. Only the next lost run gives up.
    auto preempted = f.take();
    ZASSERT(preempted);
    ZASSERT(f.fail(*preempted, ReindexQueue::Failure::Preempted).decision ==
            IndexerFixture::Decision::Requeued);
    ZASSERT(f.requeues(id) == IndexerFixture::budget);

    auto last = f.take();
    ZASSERT(last);
    ZASSERT(f.fail(*last, ReindexQueue::Failure::Lost).decision ==
            IndexerFixture::Decision::GaveUp);
    ZASSERT(!f.queue.contains(id));
    ZASSERT(f.fail(*last, ReindexQueue::Failure::Lost).decision ==
            IndexerFixture::Decision::Dropped);
}

ZEST_CASE(StaleCrashKeepsBudget) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/edited.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);
    auto stale = f.take();
    ZASSERT(stale);

    // The user fixes the file while the old bytes' dispatch is in flight:
    // the stale crash must not spend the fixed content's budget or touch
    // its pending reindex.
    f.background.enqueue(id, ReindexKind::Rebuild);
    ZASSERT(f.fail(*stale, ReindexQueue::Failure::Lost).decision ==
            IndexerFixture::Decision::Outdated);
    ZASSERT(f.requeues(id) == 0u);
    ZASSERT(f.queue.queued(id));
}

ZEST_CASE(CheckDowngradeKeepsRebuild) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/c.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);
    auto launch = f.take();
    ZASSERT(launch);

    // A Check cascade arrives mid-flight while the Rebuild pass runs. The
    // pass fails — the requeue must restore Rebuild from the taken snapshot.
    f.background.enqueue(id, ReindexKind::Check);
    ZASSERT(IndexerFixture::pending_kind(f.queue, id) == ReindexKind::Check);

    ZASSERT(f.fail(*launch, ReindexQueue::Failure::Lost).decision ==
            IndexerFixture::Decision::Requeued);
    ZASSERT(IndexerFixture::pending_kind(f.queue, id) == ReindexKind::Rebuild);
    ZASSERT(f.requeues(id) == 1u);
}

ZEST_CASE(GaveUpClearsDowngraded) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/d.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);
    auto launch = f.take();
    ZASSERT(launch);
    f.set_requeues(id, IndexerFixture::budget);

    // A Check enqueue arrives mid-flight, then the Rebuild pass spends its
    // last life. The follow-up must not stay queued: its retry is doomed.
    f.background.enqueue(id, ReindexKind::Check);
    ZASSERT(f.fail(*launch, ReindexQueue::Failure::Lost).decision ==
            IndexerFixture::Decision::GaveUp);
    ZASSERT(!f.queue.contains(id));
    ZASSERT(f.queue.queued() == 0u);
}

ZEST_CASE(OnlyUnitsBooked) {
    // A file the build does not compile as a unit is never booked, whoever
    // asks: no attempt would ever finish for it.
    IndexerFixture f;
    auto header = f.project.file_table.intern(Spelling::absolute("/fake/a.h"));
    auto unlisted = f.project.file_table.intern(Spelling::absolute("/fake/gone.cpp"));
    auto unit = list_unit(f.project.cdb, "/fake/a.cpp");

    ZEXPECT(!f.background.enqueue(header, ReindexKind::Rebuild));
    ZEXPECT(!f.background.enqueue(unlisted, ReindexKind::Check));
    ZEXPECT(f.background.enqueue(unit, ReindexKind::Check));
    ZEXPECT(IndexerFixture::pending_files(f.queue) == llvm::SmallVector<Fid>{unit});
}

ZEST_CASE(StartBooksOwed) {
    // Before its owner starts it the index runs no pass, and what is booked
    // waits. The start books what the index owes — every member it holds
    // nothing of and every outdated unit as Check, every unit owed the
    // variants a rebuild discarded as Rebuild — and runs the pass.
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    auto unindexed = list_unit(f.project.cdb, "/fake/unindexed.cpp");
    auto outdated = list_unit(f.project.cdb, "/fake/outdated.cpp");
    auto owed = list_unit(f.project.cdb, "/fake/owed.cpp");
    auto current = list_unit(f.project.cdb, "/fake/current.cpp");
    auto edited = list_unit(f.project.cdb, "/fake/edited.cpp");
    for(auto unit: {outdated, owed, current}) {
        index::TUManifest manifest;
        manifest.built_at = 1;
        manifest.tu_version = f.project.file_table.intern_version(unit, 1);
        f.project.index.apply_manifest(unit, std::move(manifest));
    }
    f.project.index.mark_outdated(outdated);
    IndexInternals::owe(f.project.index, owed);

    f.background.enqueue(edited, ReindexKind::Rebuild);
    f.background.schedule();
    f.loop.run();
    ZEXPECT(f.background.idle());
    ZEXPECT(f.failures() == 0u);
    ZEXPECT(IndexerFixture::pending_files(f.queue) == llvm::SmallVector<Fid>{edited});

    f.background.start();
    ZEXPECT(IndexerFixture::pending_kind(f.queue, unindexed) == ReindexKind::Check);
    ZEXPECT(IndexerFixture::pending_kind(f.queue, outdated) == ReindexKind::Check);
    ZEXPECT(IndexerFixture::pending_kind(f.queue, owed) == ReindexKind::Rebuild);
    ZEXPECT(IndexerFixture::pending_kind(f.queue, edited) == ReindexKind::Rebuild);
    ZEXPECT(!f.queue.contains(current));
    ZEXPECT(!f.background.idle());

    // No worker runs here: each booked unit's run fails.
    f.loop.run();
    ZEXPECT(f.background.idle());
    ZEXPECT(f.failures() == 4u);
}

ZEST_CASE(ShutdownEndsPasses) {
    // Once the project shut down, its background index runs no pass again:
    // what was booked stays booked for the next session, and nothing is
    // owed in this one.
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 60'000;
    auto unit = list_unit(f.project.cdb, "/fake/a.cpp");
    f.background.start();
    f.background.enqueue(unit, ReindexKind::Rebuild);
    auto task = f.project.shutdown();
    f.loop.schedule(task);
    f.loop.run();
    ZEXPECT(IndexerFixture::pending_kind(f.queue, unit) == ReindexKind::Rebuild);
    ZEXPECT(f.background.idle());

    f.project.settings.workers.background_delay_ms = 0;
    f.background.schedule();
    f.background.schedule(/*immediate=*/true);
    f.loop.run();
    ZEXPECT(IndexerFixture::pending_kind(f.queue, unit) == ReindexKind::Rebuild);
    ZEXPECT(f.failures() == 0u);
    ZEXPECT(f.background.idle());
}

ZEST_CASE(DroppedWithoutPending) {
    IndexerFixture f;
    auto id = f.project.file_table.intern(Spelling::absolute("/proj/gone.cpp"));
    ZASSERT(f.fail({.id = id, .seq = 1}, ReindexQueue::Failure::Lost).decision ==
            IndexerFixture::Decision::Dropped);
}

ZEST_CASE(AttemptWaitPerSeq) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 60'000;
    auto id = list_unit(f.project.cdb, "/proj/waited.cpp");
    f.background.start();
    f.background.enqueue(id, ReindexKind::Rebuild);
    auto launch = f.take();
    ZASSERT(launch);

    bool first_woke = false;
    bool second_woke = false;
    auto wait_body = [](BackgroundIndex& bg, Fid file, bool& woke) -> async::task<> {
        co_await bg.await_attempt(file);
        woke = true;
    };
    auto first = wait_body(f.background, id, first_woke);
    auto second = wait_body(f.background, id, second_woke);

    auto driver_body = [&]() -> async::task<> {
        // Schedule `first` and yield so it registers on `launch->seq` before
        // the mid-flight Check advances `latest_seq`.
        f.loop.schedule(first);
        co_await async::yield();

        f.background.enqueue(id, ReindexKind::Check);
        f.loop.schedule(second);
        co_await async::yield();

        // The flight's completion covers the sequence number its waiter
        // observed, no matter the requeue: await_attempt promises one
        // attempt, not an idle file.
        f.wake_waiters(id, launch->seq);
        co_await async::yield();
        ZASSERT(first_woke);
        ZASSERT(!second_woke);

        f.wake_waiters(id, f.seq(id));
        co_await async::yield();
        ZASSERT(second_woke);

        co_await f.background.stop();
    };
    auto driver = driver_body();
    f.loop.schedule(driver);
    f.loop.run();

    ZASSERT(first_woke);
    ZASSERT(second_woke);
}

ZEST_CASE(AwaitAttemptReturnsWhenPassesDisallowed) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/wait.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);

    auto check_immediate = [&] {
        bool woke = false;
        auto wait_task = [](BackgroundIndex& bg, Fid file, bool& done) -> async::task<> {
            co_await bg.await_attempt(file);
            done = true;
        }(f.background, id, woke);
        f.loop.schedule(wait_task);
        f.loop.run();
        ZEXPECT(woke);
    };

    // Off (not yet started)
    check_immediate();

    // Manually paused after start
    f.background.set_manual_pause(true);
    f.background.start();
    check_immediate();

    // Leased while automatic
    f.background.set_manual_pause(false);
    {
        auto lease = f.background.acquire_lease();
        check_immediate();
    }

    // Stopped
    auto stop = f.background.stop();
    f.loop.schedule(stop);
    f.loop.run();
    f.background.enqueue(id, ReindexKind::Rebuild);
    check_immediate();
}

ZEST_CASE(WaitIdleWakesWhenScheduledPassStopped) {
    // Regression: wait_idle() parked while an idle timer is armed must wake
    // cleanly if stop() cancels the scheduled pass before dispatch.
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 60'000;
    list_unit(f.project.cdb, "/fake/a.cpp");
    f.background.start();
    ZEXPECT(f.background.scheduled());

    bool idle_woke = false;
    auto waiter = [](BackgroundIndex& bg, bool& done) -> async::task<> {
        co_await bg.wait_idle();
        done = true;
    }(f.background, idle_woke);
    auto stopper = [](BackgroundIndex& bg) -> async::task<> {
        co_await async::yield();
        co_await bg.stop();
    }(f.background);
    f.loop.schedule(waiter);
    f.loop.schedule(stopper);
    f.loop.run();

    ZEXPECT(idle_woke);
    ZEXPECT(f.background.idle());
}

ZEST_CASE(RebuildResetsBudget) {
    IndexerFixture f;
    auto id = list_unit(f.project.cdb, "/proj/fixed.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);

    for(int i = 0; i < 2; i += 1) {
        auto taken = f.take();
        ZASSERT(taken);
        ZASSERT(f.fail(*taken, ReindexQueue::Failure::Lost).decision ==
                IndexerFixture::Decision::Requeued);
    }
    ZASSERT(f.requeues(id) == 2u);

    // New Rebuild starts a fresh retry budget.
    f.background.enqueue(id, ReindexKind::Rebuild);
    ZASSERT(f.requeues(id) == 0u);

    // A Check cascade keeps the lost-run count.
    auto taken = f.take();
    ZASSERT(taken);
    ZASSERT(f.fail(*taken, ReindexQueue::Failure::Lost).decision ==
            IndexerFixture::Decision::Requeued);
    f.background.enqueue(id, ReindexKind::Check);
    ZASSERT(f.requeues(id) == 1u);
}

ZEST_CASE(PassSnapshotBoundary) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;

    auto a = list_unit(f.project.cdb, "/fake/a.cpp");
    auto b = list_unit(f.project.cdb, "/fake/b.cpp");

    f.background.enqueue(a, ReindexKind::Rebuild);
    f.background.enqueue(b, ReindexKind::Rebuild);
    f.background.start();

    // List `c` after start() so it is not scanned into the first pass; the
    // first Report enqueues it mid-pass and it must wait for the second pass.
    auto c = list_unit(f.project.cdb, "/fake/c.cpp");
    bool grew = false;
    std::vector<BackgroundIndex::Progress> ends;
    auto conn = f.background.on_progress_changed.connect([&] {
        auto& progress = f.background.progress();
        if(progress.stage == BackgroundIndex::Progress::Stage::Report && !grew) {
            grew = true;
            f.background.enqueue(c, ReindexKind::Rebuild);
        }
        if(progress.stage == BackgroundIndex::Progress::Stage::End) {
            ends.push_back(progress);
        }
    });

    f.loop.run();

    ZASSERT(grew);
    ZASSERT(ends.size() == 2u);
    ZASSERT(ends[0].total == 2u);
    ZASSERT(ends[0].completed == 2u);
    ZASSERT(ends[0].indexed == 0u);
    ZASSERT(ends[0].failed == 2u);
    ZASSERT(ends[1].total == 1u);
    ZASSERT(ends[1].completed == 1u);
    ZASSERT(f.queue.queued() == 0u);
    ZASSERT(f.failures() == 3u);
    ZASSERT(f.background.idle());
}

ZEST_CASE(PauseResumesPass) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;

    auto a = list_unit(f.project.cdb, "/fake/a.cpp");
    auto b = list_unit(f.project.cdb, "/fake/b.cpp");
    f.background.enqueue(a, ReindexKind::Rebuild);
    f.background.enqueue(b, ReindexKind::Rebuild);

    // Soft-pause from inside the pass (the first Report), resume from a
    // separately scheduled task: the feeder must park on the resume event
    // and drain the rest of the pass afterwards.
    bool paused = false;
    auto conn = f.background.on_progress_changed.connect([&] {
        if(f.background.progress().stage == BackgroundIndex::Progress::Stage::Report && !paused) {
            paused = true;
            f.background.pause();
        }
    });

    f.background.start();
    auto resume_body = [&]() -> async::task<> {
        while(!paused) {
            co_await async::yield();
        }
        f.background.resume();
    };
    auto resumer = resume_body();
    f.loop.schedule(resumer);
    f.loop.run();

    ZASSERT(paused);
    ZASSERT(f.queue.queued() == 0u);
    ZASSERT(f.failures() == 2u);
    ZASSERT(f.background.idle());
}

ZEST_CASE(CollectingSkippedDiagnosticsRespectsBuildPolicy) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 60'000;
    auto regular = list_unit(f.project.cdb, "/fake/regular.cpp");
    f.project.cdb.add_command("/fake",
                              "/fake/pch.h",
                              llvm::StringRef("clang++ -x c++-header -o pch.h.pch pch.h"));
    auto build_backed = f.project.file_table.intern(Spelling::absolute("/fake/pch.h"));
    ZASSERT(f.project.compiled_by_build(build_backed));
    ZASSERT(!f.project.compiled_by_build(regular));
    f.background.start({.skipped_diagnostics = true});

    // A regular unit dispatched without explicit diagnostics collects them
    // whenever options.skipped_diagnostics is enabled; a build-backed unit
    // only collects them when explicitly requested.
    f.background.enqueue(regular, ReindexKind::Check, /*diagnostics=*/false);
    auto reg_taken = f.take();
    ZASSERT(reg_taken);
    ZEXPECT(reg_taken->id == regular);
    ZEXPECT(f.background.collecting_skipped_diagnostics(regular));
    f.queue.finish(*reg_taken);

    f.background.enqueue(build_backed, ReindexKind::Check, /*diagnostics=*/false);
    auto first = f.take();
    ZASSERT(first);
    ZEXPECT(first->id == build_backed);
    ZEXPECT(!f.background.collecting_skipped_diagnostics(build_backed));
    f.queue.finish(*first);

    f.background.enqueue(build_backed, ReindexKind::Check, /*diagnostics=*/true);
    auto second = f.take();
    ZASSERT(second);
    ZEXPECT(second->id == build_backed);
    ZEXPECT(f.background.collecting_skipped_diagnostics(build_backed));

    auto stop = f.background.stop();
    f.loop.schedule(stop);
    f.loop.run();
}

};  // ZEST_SUITE(BackgroundIndexRequeue)

/// The index's serving-neutral change reports and the background index
/// taking them: every index-changing source reports the reindexes it owes
/// and the index changes.
ZEST_SUITE(BackgroundIndexReports) {

ZEST_CASE(MergeReportsIndexChanged) {
    IndexerFixture f;
    TempDir tmp;
    tmp.touch("main.cpp", "int value() { return 1; }\n");
    auto indexed = index_file(tmp, tmp.path("main.cpp"));
    ZASSERT(!indexed.data.empty());

    ZASSERT(f.merge(indexed.data));

    ZASSERT(ranges::contains(f.changed,
                             f.project.file_table.intern(Spelling::absolute(indexed.tu_path))));
}

ZEST_CASE(DropReportsServedIndex) {
    IndexerFixture f;
    TempDir tmp;
    tmp.touch("dep.h", "#pragma once\ninline int dep() { return 1; }\n");
    tmp.touch("main.cpp", "#include \"dep.h\"\nint use() { return dep(); }\n");
    auto indexed = index_file(tmp, tmp.path("main.cpp"));
    ZASSERT(!indexed.data.empty());
    ZASSERT(f.merge(indexed.data));

    auto tu_id = f.project.file_table.intern(Spelling::absolute(indexed.tu_path));
    auto header_id = f.project.file_table.intern(Spelling::absolute(tmp.path("dep.h")));

    f.changed.clear();
    index::IndexReport report;
    f.project.index.drop(tu_id, report);
    ZASSERT(ranges::contains(report.index_changed(), tu_id));
    ZASSERT(ranges::contains(report.index_changed(), header_id));

    f.project.take_report(report);
    ZASSERT(ranges::contains(f.changed, header_id));
}

ZEST_CASE(RetireReportsIndexChanged) {
    IndexerFixture f;
    TempDir tmp;
    tmp.touch("dep.h", "#pragma once\ninline int dep() { return 1; }\n");
    tmp.touch("main.cpp", "#include \"dep.h\"\nint use() { return dep(); }\n");
    open_store(tmp, f.project);
    auto indexed = index_file(tmp, tmp.path("main.cpp"));
    ZASSERT(!indexed.data.empty());
    ZASSERT(f.merge(indexed.data));
    f.save();

    tmp.touch("main.cpp", "int use() { return 0; }\n");
    auto second = index_file(tmp, tmp.path("main.cpp"));
    ZASSERT(!second.data.empty());
    ZASSERT(f.merge(second.data));

    auto header_id = f.project.file_table.intern(Spelling::absolute(tmp.path("dep.h")));
    ZASSERT(f.project.index.shard(header_id) != nullptr);

    f.changed.clear();
    f.save();

    ZASSERT(!f.project.index.shard(header_id));
    ZASSERT(ranges::contains(f.changed, header_id));
}

ZEST_CASE(IndexFirstRearmsTimer) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 60'000;

    auto id = list_unit(f.project.cdb, "/fake/a.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);
    f.background.start();
    f.background.index_first(id);
    f.loop.run();

    ZASSERT(f.background.idle());
    ZASSERT(f.failures() == 1u);
}

ZEST_CASE(OtherCommandNotSkipped) {
    TempDir tmp;
    tmp.touch("same.cpp", "int same() { return 1; }\n");
    tmp.touch("moved.cpp", "int moved() { return 2; }\n");
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    f.project.cdb.add_command(tmp.root,
                              tmp.path("same.cpp"),
                              llvm::StringRef("clang++ -c same.cpp"));
    f.project.cdb.add_command(tmp.root,
                              tmp.path("moved.cpp"),
                              llvm::StringRef("clang++ -c moved.cpp"));
    auto same = f.project.file_table.intern(Spelling::absolute(tmp.path("same.cpp")));
    auto moved = f.project.file_table.intern(Spelling::absolute(tmp.path("moved.cpp")));
    ZASSERT(f.merge(index_file(tmp, tmp.path("same.cpp")).data));
    ZASSERT(f.project.index.merge(index_file(tmp, tmp.path("moved.cpp")).data,
                                  {},
                                  f.project.command_identity(moved) + 1));

    f.background.enqueue(same, ReindexKind::Check);
    f.background.enqueue(moved, ReindexKind::Check);
    f.background.start();
    f.loop.run();

    // No worker runs here: the run fails, the skip does not.
    ZEXPECT(!f.background.failed(same));
    ZEXPECT(f.background.failed(moved));
}

ZEST_CASE(SaveStartsOwedPass) {
    TempDir tmp;
    tmp.touch("main.cpp", "int use() { return 0; }\n");
    IndexerFixture f;
    open_store(tmp, f.project);
    f.project.settings.workers.background_delay_ms = 0;
    f.background.start();
    f.loop.run();
    f.project.database = std::make_unique<FailingDatabase>(std::move(f.project.database), true);
    f.list_units(tmp, {{"main.cpp"}});
    ZASSERT(f.merge(index_file(tmp, tmp.path("main.cpp")).data));

    auto task = f.project.save();
    f.loop.schedule(task);
    f.loop.run();

    ZASSERT(f.background.idle());
    ZEXPECT(f.failures() == 1u);
}

ZEST_CASE(SaveKeepsQueuedSchedule) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    f.background.start();
    f.loop.run();
    f.project.settings.workers.background_delay_ms = 60'000;

    auto id = list_unit(f.project.cdb, "/fake/a.cpp");
    f.background.enqueue(id, ReindexKind::Rebuild);
    auto task = f.project.save();
    f.loop.schedule(task);
    f.loop.run();

    ZEXPECT(f.background.queue().queued() == 1u);
    ZEXPECT(f.failures() == 0u);
}

ZEST_CASE(IndexFirstSparesPass) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;

    llvm::SmallVector<Fid> files;
    for(auto name: {"/fake/a.cpp", "/fake/b.cpp", "/fake/c.cpp"}) {
        files.push_back(list_unit(f.project.cdb, name));
        f.background.enqueue(files.back(), ReindexKind::Check);
    }

    std::vector<llvm::SmallVector<Fid>> passes(1);
    std::vector<std::size_t> completed;
    auto finished = f.background.on_attempt_finished.connect([&](Fid id) {
        if(passes.size() == 1 && passes.front().empty()) {
            f.background.index_first(id);
        }
        passes.back().push_back(id);
    });
    auto conn = f.background.on_progress_changed.connect([&] {
        if(f.background.progress().stage == BackgroundIndex::Progress::Stage::End) {
            completed.push_back(f.background.progress().completed);
            passes.emplace_back();
        }
    });
    f.background.start();
    f.loop.run();

    ZEXPECT(passes.size() == 3u);
    ZEXPECT(completed == std::vector<std::size_t>{3, 1});
    ZEXPECT(passes[0] == files);
    ZEXPECT(passes[1] == llvm::SmallVector<Fid>{files[0]});
    ZEXPECT(f.background.idle());
}

ZEST_CASE(EmptyPassBuildsSearch) {
    TempDir tmp;
    tmp.touch("main.cpp", "int value() { return 1; }\n");
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    open_store(tmp, f.project);
    auto indexed = index_file(tmp, tmp.path("main.cpp"));
    ZASSERT(!indexed.data.empty());
    ZASSERT(f.merge(indexed.data));
    f.save();
    ZASSERT(!f.project.index.search_index().loaded());

    f.background.start();
    f.loop.run();
    ZEXPECT(f.project.index.search_index().loaded());
}

ZEST_CASE(EmptyPassDiscardsDamage) {
    struct DamagedPage final : ForwardingDatabase {
        using ForwardingDatabase::ForwardingDatabase;

        bool damaged = false;

        bool* condemned;

        bool corrupted() const override {
            return damaged || real->corrupted();
        }

        void condemn() override {
            *condemned = true;
            real->condemn();
        }
    };

    TempDir tmp;
    tmp.touch("main.cpp", "int value() { return 1; }\n");
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    open_store(tmp, f.project);
    bool condemned = false;
    auto spy = std::make_unique<DamagedPage>(std::move(f.project.database));
    spy->condemned = &condemned;
    auto& page = *spy;
    f.project.database = std::move(spy);
    auto indexed = index_file(tmp, tmp.path("main.cpp"));
    ZASSERT(!indexed.data.empty());
    ZASSERT(f.merge(indexed.data));
    f.save(index::SearchRebuild::Idle);
    ZASSERT(!f.project.index.search_update_due(index::SearchRebuild::Idle));
    ZASSERT(!f.project.index.damaged());

    page.damaged = true;
    ZEXPECT(f.project.index.damaged());
    f.background.start();
    f.loop.run();
    ZEXPECT(condemned);
}

ZEST_CASE(ManualPauseQueuesAndResumes) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    auto a = list_unit(f.project.cdb, "/fake/a.cpp");

    f.background.set_manual_pause(true);
    f.background.start();
    f.loop.run();

    ZEXPECT(f.background.manual_paused());
    ZEXPECT(f.background.hard_paused());
    ZEXPECT(!f.background.pass_allowed());
    ZEXPECT(f.background.idle());
    ZEXPECT(f.background.queue().queued() == 1u);
    ZEXPECT(f.failures() == 0u);

    // await_attempt returns immediately when paused instead of deadlocking.
    bool awaited = false;
    auto wait_task = [](BackgroundIndex& bg, Fid id, bool& done) -> async::task<> {
        co_await bg.await_attempt(id);
        done = true;
    }(f.background, a, awaited);
    f.loop.schedule(wait_task);
    f.loop.run();
    ZEXPECT(awaited);

    // Resuming drains what accumulated while paused.
    f.background.set_manual_pause(false);
    f.loop.run();
    ZEXPECT(!f.background.manual_paused());
    ZEXPECT(f.background.idle());
    ZEXPECT(f.background.queue().queued() == 0u);
    ZEXPECT(f.failures() == 1u);
}

ZEST_CASE(OneOffDrainsThenStaysPaused) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    auto a = list_unit(f.project.cdb, "/fake/a.cpp");
    list_unit(f.project.cdb, "/fake/b.cpp");

    f.background.set_manual_pause(true);
    f.background.start();
    f.loop.run();
    ZEXPECT(f.background.queue().queued() == 2u);

    auto gen = f.background.pause_generation();
    ZEXPECT(f.background.start_one_off());
    bool completed = false;
    auto drain_waiter = [](BackgroundIndex& bg, std::uint64_t g, bool& ok) -> async::task<> {
        ok = co_await bg.wait_drain(g);
    }(f.background, gen, completed);
    f.loop.schedule(drain_waiter);
    f.loop.run();
    ZEXPECT(completed);
    ZEXPECT(f.background.manual_paused());
    ZEXPECT(!f.background.pass_allowed());
    ZEXPECT(f.background.idle());
    ZEXPECT(f.background.queue().queued() == 0u);
    ZEXPECT(f.failures() == 2u);

    // Later edits stay queued while manual pause remains in force.
    f.background.enqueue(a, ReindexKind::Rebuild);
    f.background.schedule(true);
    f.loop.run();
    ZEXPECT(f.background.queue().queued() == 1u);
    ZEXPECT(f.failures() == 2u);
}

ZEST_CASE(WaitDrainWakesImmediatelyOnPauseAndResume) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 60'000;
    list_unit(f.project.cdb, "/fake/a.cpp");

    f.background.set_manual_pause(true);
    f.background.start();
    f.loop.run();

    auto gen = f.background.pause_generation();
    ZEXPECT(f.background.start_one_off());
    // Soft-pause so the drain waits before interrupting it.
    f.background.pause();

    bool completed = true;
    auto waiter = [](BackgroundIndex& bg, std::uint64_t g, bool& ok) -> async::task<> {
        ok = co_await bg.wait_drain(g);
    }(f.background, gen, completed);
    auto interrupter = [](BackgroundIndex& bg) -> async::task<> {
        co_await async::yield();
        bg.set_manual_pause(true);
        // Immediate resume starts unrelated automatic work; wait_drain must
        // still report false for the interrupted drain.
        bg.set_manual_pause(false);
        bg.resume();
    }(f.background);
    f.loop.schedule(waiter);
    f.loop.schedule(interrupter);
    f.loop.run();

    ZEXPECT(!completed);
    ZEXPECT(f.background.idle());
}

ZEST_CASE(SaveGeneratedWorkStaysInsideManualDrain) {
    // A manual one-off drain whose save encounters a corrupt database must
    // drain the newly owed units before returning to Paused.
    TempDir tmp;
    tmp.touch("main.cpp", "int use() { return 0; }\n");
    IndexerFixture f;
    open_store(tmp, f.project);
    f.project.settings.workers.background_delay_ms = 0;

    f.background.set_manual_pause(true);
    f.background.start();
    f.loop.run();

    f.project.database = std::make_unique<FailingDatabase>(std::move(f.project.database), true);
    f.list_units(tmp, {{"main.cpp"}});
    ZASSERT(f.merge(index_file(tmp, tmp.path("main.cpp")).data));
    ZEXPECT(f.project.has_unsaved_state());
    ZEXPECT(f.background.queue().queued() == 0u);

    auto gen = f.background.pause_generation();
    ZEXPECT(f.background.start_one_off());
    bool completed = false;
    auto waiter = [](BackgroundIndex& bg, std::uint64_t g, bool& ok) -> async::task<> {
        ok = co_await bg.wait_drain(g);
    }(f.background, gen, completed);
    f.loop.schedule(waiter);
    f.loop.run();

    ZEXPECT(completed);
    ZEXPECT(f.background.manual_paused());
    ZEXPECT(f.background.idle());
    ZEXPECT(f.background.queue().queued() == 0u);
    ZEXPECT(f.failures() == 1u);
}

ZEST_CASE(ReindexDuringAbortedPassSurvives) {
    // Pausing an active pass and immediately requesting a one-off drain while
    // the aborted pass is still unwinding must not let the old pass's tail
    // reset Mode::Drain back to Paused and strand the remaining work.
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    list_unit(f.project.cdb, "/fake/a.cpp");
    list_unit(f.project.cdb, "/fake/b.cpp");

    bool triggered = false;
    std::uint64_t drain_gen = 0;
    auto conn = f.background.on_progress_changed.connect([&] {
        if(!triggered &&
           f.background.progress().stage == BackgroundIndex::Progress::Stage::Report) {
            triggered = true;
            f.background.set_manual_pause(true);
            drain_gen = f.background.pause_generation();
            ZEXPECT(f.background.start_one_off());
        }
    });

    f.background.start();
    bool drain_ok = false;
    auto waiter_body = [&]() -> async::task<> {
        while(!triggered) {
            co_await async::yield();
        }
        drain_ok = co_await f.background.wait_drain(drain_gen);
    };
    auto waiter = waiter_body();
    f.loop.schedule(waiter);
    f.loop.run();

    ZEXPECT(triggered);
    ZEXPECT(drain_ok);
    ZEXPECT(f.background.manual_paused());
    ZEXPECT(f.background.idle());
    ZEXPECT(f.background.queue().queued() == 0u);
    ZEXPECT(f.failures() == 2u);
}

ZEST_CASE(PauseThenImmediateResumeRunsPass) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 50;
    list_unit(f.project.cdb, "/fake/a.cpp");

    f.background.start();
    f.background.set_manual_pause(true);
    f.background.set_manual_pause(false);
    f.loop.run();

    ZEXPECT(f.background.idle());
    ZEXPECT(f.background.queue().queued() == 0u);
    ZEXPECT(f.failures() == 1u);
}

ZEST_CASE(LeaseRefCountAndRestoresPriorState) {
    IndexerFixture f;
    f.project.settings.workers.background_delay_ms = 0;
    auto a = list_unit(f.project.cdb, "/fake/a.cpp");

    f.background.start();
    f.loop.run();
    ZEXPECT(f.failures() == 1u);

    auto b = list_unit(f.project.cdb, "/fake/b.cpp");

    // Nested leases while auto-indexing: releasing the first stays paused,
    // releasing the last automatically drains queued work.
    {
        auto lease1 = f.background.acquire_lease();
        auto lease2 = f.background.acquire_lease();
        ZEXPECT(f.background.lease_count() == 2u);
        ZEXPECT(f.background.hard_paused());
        ZEXPECT(!f.background.start_one_off());

        f.background.enqueue(b, ReindexKind::Rebuild);
        f.background.schedule(true);
        f.loop.run();
        ZEXPECT(f.background.queue().queued() == 1u);

        { auto dropped = std::move(lease2); }
        ZEXPECT(f.background.lease_count() == 1u);
        ZEXPECT(f.background.hard_paused());
        f.loop.run();
        ZEXPECT(f.background.queue().queued() == 1u);
    }
    ZEXPECT(f.background.lease_count() == 0u);
    ZEXPECT(!f.background.hard_paused());
    f.loop.run();
    ZEXPECT(f.background.queue().queued() == 0u);
    ZEXPECT(f.failures() == 2u);

    // Manual pause changed while a lease is held is honored when the lease
    // drops.
    {
        auto lease = f.background.acquire_lease();
        f.background.set_manual_pause(true);
        f.background.enqueue(a, ReindexKind::Rebuild);
        f.loop.run();
        ZEXPECT(f.background.queue().queued() == 1u);
    }
    f.loop.run();
    ZEXPECT(f.background.manual_paused());
    ZEXPECT(f.background.queue().queued() == 1u);
    ZEXPECT(f.failures() == 2u);
}

};  // ZEST_SUITE(BackgroundIndexReports)

}  // namespace
}  // namespace clice::testing
