module clice;

import :support.logging;
import :unittests.utils.anomaly_capture;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.file_table;
import :vfs.path;

namespace clice::testing {

namespace {

using Clock = vfs::DiskState::Clock;
using CheckResult = vfs::DiskState::CheckResult;
using namespace std::chrono_literals;

/// A file table whose schedule runs on a clock the test turns, with a
/// package root at `pkg/` and the workspace everywhere else.
struct Fixture {
    TempDir tmp;
    FileTable table;
    vfs::DiskState& disk = table.disk;
    Clock::time_point time = Clock::now();

    Fixture() {
        disk.now = [this] {
            return time;
        };
        tmp.mkdir("pkg");
        disk.add_root(identity("pkg"), vfs::DiskState::package_policy);
    }

    std::string identity(llvm::StringRef relative) const {
        return CanonicalPath(Spelling::absolute(tmp.path(relative))).str();
    }

    /// A file written long enough ago that its reads confirm its stamp.
    Fid file(llvm::StringRef relative, llvm::StringRef content) {
        tmp.touch(relative, content);
        auto path = tmp.path(relative);
        age_file(path);
        return table.intern(Spelling::absolute(path));
    }

    void rewrite(llvm::StringRef relative, llvm::StringRef content) {
        tmp.touch(relative, content);
    }

    std::uint64_t hash_of(Fid fid) {
        auto obs = disk.current(fid);
        ZEXPECT(obs);
        return obs ? obs->hash : 0;
    }

    llvm::SmallVector<Fid> tick() {
        disk.tick(1h);
        return disk.take_changes();
    }
};

ZEST_SUITE(DiskState) {

ZEST_CASE(WorkspaceAlwaysLooks) {
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.rewrite("src/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Stale);
}

ZEST_CASE(PackageTrustedUntilDue) {
    Fixture f;
    auto fid = f.file("pkg/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.rewrite("pkg/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);

    f.time += vfs::DiskState::package_policy.min;
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Stale);
    ZASSERT(f.disk.take_changes() == llvm::SmallVector<Fid>{fid});
}

ZEST_CASE(SlowChecksTrustRecentLooks) {
    // Where every look is slow, a check of a workspace file trusts what the
    // last turn's look found, for ten times what that turn cost and at most
    // longest_trust; then it looks again.
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.disk.now = [&f] {
        return f.time += 40ms;
    };
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    f.disk.now = [&f] {
        return f.time;
    };
    f.rewrite("src/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    ZASSERT(f.disk.checks.trusted == 1u);

    f.time += vfs::DiskState::longest_trust;
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Stale);
}

ZEST_CASE(FailedReadEndsTrust) {
    // A look that cannot read the file ends the trust in what an earlier
    // look found.
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.disk.now = [&f] {
        return f.time += 40ms;
    };
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    f.disk.now = [&f] {
        return f.time;
    };
    ZASSERT(fs::remove(f.tmp.path("src/a.h")));
    f.tmp.mkdir("src/a.h");
    ZASSERT(!f.disk.current(fid));
    ZEXPECT(f.disk.check(fid, hash) != CheckResult::Fresh);
    ZEXPECT(f.disk.checks.trusted == 0u);
}

ZEST_CASE(BuildReadIsNoLook) {
    // A build's read of a file nobody looked at is no look a check trusts:
    // the file may have changed since the build read it.
    Fixture f;
    auto looked = f.file("src/a.h", "int a;\n");
    auto read = f.file("src/b.h", "int b;\n");
    auto read_hash = llvm::xxh3_64bits("int b;\n");
    auto hash = f.hash_of(looked);
    f.disk.now = [&f] {
        return f.time += 40ms;
    };
    ZASSERT(f.disk.check(looked, hash) == CheckResult::Fresh);
    f.disk.now = [&f] {
        return f.time;
    };
    f.disk.consumed(read, read_hash);
    f.rewrite("src/b.h", "int c;\n");
    ZEXPECT(f.disk.check(read, read_hash) == CheckResult::Stale);
}

ZEST_CASE(MarkAddedIsChange) {
    // The text stays as it was: what clang builds from the bytes does not.
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.rewrite("src/a.h", "\xEF\xBB\xBFint a;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Stale);
    ZASSERT(f.disk.take_changes() == llvm::SmallVector<Fid>{fid});
}

ZEST_CASE(ChecksCounted) {
    Fixture f;
    auto installed = f.file("pkg/a.h", "int a;\n");
    auto local = f.file("src/b.h", "int b;\n");
    f.disk.check(installed, f.hash_of(installed));
    f.disk.check(local, f.hash_of(local));
    ZASSERT(f.disk.checks.trusted == 1u);
    ZASSERT(f.disk.checks.looked == 1u);
}

ZEST_CASE(TrustedMissingStays) {
    // A place a build found empty under a package root is not looked at
    // again before it is due.
    Fixture f;
    auto fid = f.table.intern(Spelling::absolute(f.tmp.path("pkg/none.h")));
    f.disk.saw_missing(fid);
    ZASSERT(f.disk.take_changes().empty());
    f.file("pkg/none.h", "int a;\n");
    ZASSERT(!f.disk.present(fid));
    f.time += vfs::DiskState::package_policy.min;
    ZASSERT(f.disk.present(fid));
}

ZEST_CASE(TrustOnlyConfirms) {
    // A build that read newer bytes than the last look is not told they
    // changed: only a look may say so.
    Fixture f;
    auto fid = f.file("pkg/a.h", "int a;\n");
    f.hash_of(fid);
    f.rewrite("pkg/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, llvm::xxh3_64bits("int b;\n")) == CheckResult::Fresh);
    ZASSERT(f.disk.take_changes() == llvm::SmallVector<Fid>{fid});

    // Nor that a place it found empty, after an upgrade removed the file
    // there, is still filled.
    auto gone = f.file("pkg/gone.h", "int c;\n");
    f.hash_of(gone);
    fs::remove_all(f.tmp.path("pkg/gone.h"));
    ZASSERT(!f.disk.present(gone));
}

ZEST_CASE(OneLookPerTurn) {
    Fixture f;
    int turns = 0;
    f.disk.on_turn = [&] {
        turns += 1;
    };
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    ZASSERT(f.disk.check(fid, hash + 1) == CheckResult::Stale);
    f.rewrite("src/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    ZASSERT(f.disk.checks.looked == 1u);
    ZASSERT(turns == 1);

    f.disk.end_turn();
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Stale);
    ZASSERT(f.disk.checks.looked == 2u);
    ZASSERT(turns == 2);
}

ZEST_CASE(TurnEndsBeforeIO) {
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    std::vector<CheckResult> results;
    async::event_loop loop;
    auto body = [&]() -> async::task<> {
        async::task_group<> turns;
        turns.spawn(f.disk.end_turns(loop));
        results.push_back(f.disk.check(fid, hash));
        f.rewrite("src/a.h", "int b;\n");
        results.push_back(f.disk.check(fid, hash));
        // No event: a turn ends in the loop's prepare phase, which a timer
        // resumes after.
        co_await async::sleep(1, loop);
        results.push_back(f.disk.check(fid, hash));
        turns.cancel();
        co_await turns.join();
    };
    loop.schedule(body());
    loop.run();
    ZASSERT(results == std::vector{CheckResult::Fresh, CheckResult::Fresh, CheckResult::Stale});
}

ZEST_CASE(MissingDropsPair) {
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    f.hash_of(fid);
    auto stamp = vfs::Stamp::of(*fs::status(f.tmp.path("src/a.h")));
    ZASSERT(f.disk.cached_hash(fid, stamp));
    fs::remove_all(f.tmp.path("src/a.h"));
    f.disk.look(llvm::ArrayRef<Fid>{fid});
    ZASSERT(!f.disk.cached_hash(fid, stamp).has_value());
}

ZEST_CASE(OtherLookReplacesTurn) {
    // A save's look within the turn is what the turn's later checks see.
    Fixture f;
    f.disk.on_turn = [] {
    };
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    f.rewrite("src/a.h", "int b;\n");
    f.disk.look(llvm::ArrayRef<Fid>{fid});
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Stale);
}

ZEST_CASE(LookJoinsOpenTurn) {
    // A look at a file the turn has not checked yet answers its checks too.
    Fixture f;
    f.disk.on_turn = [] {
    };
    auto a = f.file("src/a.h", "int a;\n");
    auto b = f.file("src/b.h", "int b;\n");
    auto hash = f.hash_of(a);
    ZASSERT(f.disk.check(b, f.hash_of(b)) == CheckResult::Fresh);
    f.rewrite("src/a.h", "int c;\n");
    f.disk.look(llvm::ArrayRef<Fid>{a});
    ZASSERT(f.disk.check(a, hash) == CheckResult::Stale);
    ZASSERT(f.disk.checks.looked == 1u);
}

ZEST_CASE(UnownedCheckLooksAlone) {
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    f.rewrite("src/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Stale);
}

ZEST_CASE(DeepestRootDecides) {
    // A workspace root registered after a package root inside it leaves
    // the package's files trusted.
    Fixture f;
    f.disk.add_root(CanonicalPath(Spelling::absolute(f.tmp.root)).str(),
                    vfs::DiskState::workspace_policy);
    auto fid = f.file("pkg/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.rewrite("pkg/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
}

ZEST_CASE(TickLooksWhenDue) {
    Fixture f;
    auto fid = f.file("pkg/a.h", "int a;\n");
    f.hash_of(fid);
    f.rewrite("pkg/a.h", "int b;\n");
    ZASSERT(f.tick().empty());
    f.time += vfs::DiskState::package_policy.min;
    ZASSERT(f.tick() == llvm::SmallVector<Fid>{fid});
}

ZEST_CASE(QuietLooksBackOff) {
    // An unchanged look doubles the interval; a change drops it back.
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    f.hash_of(fid);
    f.time += 1s;
    ZASSERT(f.tick().empty());

    f.rewrite("src/a.h", "int b;\n");
    f.time += 1s;
    ZASSERT(f.tick().empty());
    f.time += 1s;
    ZASSERT(f.tick() == llvm::SmallVector<Fid>{fid});

    f.rewrite("src/a.h", "int c;\n");
    f.time += 1s;
    ZASSERT(f.tick() == llvm::SmallVector<Fid>{fid});
}

ZEST_CASE(BackOffCapped) {
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    f.hash_of(fid);
    for(int i = 0; i < 10; i += 1) {
        f.time += vfs::DiskState::workspace_policy.max;
        f.tick();
    }
    f.rewrite("src/a.h", "int b;\n");
    f.time += vfs::DiskState::workspace_policy.max;
    ZASSERT(f.tick() == llvm::SmallVector<Fid>{fid});
}

ZEST_CASE(LookPostponesTick) {
    // Any look, a check's included, restarts the wait for the next one.
    Fixture f;
    auto fid = f.file("src/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.time += 900ms;
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    f.rewrite("src/a.h", "int b;\n");
    f.time += 200ms;
    ZASSERT(f.tick().empty());
}

ZEST_CASE(ExpiredLooksAgain) {
    Fixture f;
    auto a = f.file("pkg/a.h", "int a;\n");
    auto b = f.file("pkg/sub/b.h", "int b;\n");
    auto hash = f.hash_of(b);
    f.hash_of(a);
    f.rewrite("pkg/a.h", "int c;\n");
    f.rewrite("pkg/sub/b.h", "int d;\n");

    f.disk.expire_under(f.identity("pkg/sub"));
    ZASSERT(f.disk.check(b, hash) == CheckResult::Stale);
    ZASSERT(f.tick() == llvm::SmallVector<Fid>{b});
}

ZEST_CASE(LookNowAtAny) {
    // A save looks at the open documents' files at once, due or not.
    Fixture f;
    auto a = f.file("pkg/a.h", "int a;\n");
    f.hash_of(a);
    f.rewrite("pkg/a.h", "int c;\n");
    f.disk.look(llvm::ArrayRef<Fid>{a, a});
    ZASSERT(f.disk.take_changes() == llvm::SmallVector<Fid>{a});
}

ZEST_CASE(FindMissingReadsNothing) {
    Fixture f;
    auto here = f.file("src/a.h", "int a;\n");
    auto gone = f.table.intern(Spelling::absolute(f.tmp.path("src/gone.h")));
    f.disk.find_missing(llvm::ArrayRef<Fid>{here, gone});
    ZASSERT(f.disk.seen_missing(gone));
    ZASSERT(!f.disk.seen_missing(here));
    ZASSERT(!f.disk.seen_hash(here).has_value());
}

ZEST_CASE(RootAddedLater) {
    // A root registered after its files were seen governs them from then.
    Fixture f;
    auto fid = f.file("lib/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    f.disk.add_root(f.identity("lib"), vfs::DiskState::package_policy);
    f.rewrite("lib/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
}

ZEST_CASE(BudgetLeavesRest) {
    Fixture f;
    std::vector<Fid> fids;
    for(int i = 0; i < 4; i += 1) {
        auto name = std::format("src/{}.h", i);
        fids.push_back(f.file(name, "int a;\n"));
        f.hash_of(fids.back());
        f.rewrite(name, "int b;\n");
    }
    f.time += 1s;
    f.disk.tick(Clock::duration::zero());
    ZASSERT(f.disk.take_changes().size() == 1u);
    f.disk.tick(1h);
    ZASSERT(f.disk.take_changes().size() == 3u);
}

ZEST_CASE(ConsumedIsFirstLook) {
    // A build's read of a file nobody looked at stands as the first look:
    // the disk moving on from it is a change.
    Fixture f;
    auto fid = f.file("src/a.h", "int b;\n");
    f.disk.consumed(fid, llvm::xxh3_64bits("int a;\n"));
    f.hash_of(fid);
    ZASSERT(f.disk.take_changes() == llvm::SmallVector<Fid>{fid});

    f.disk.consumed(fid, llvm::xxh3_64bits("int a;\n"));
    ZASSERT(f.disk.seen_hash(fid) == llvm::xxh3_64bits("int b;\n"));
}

ZEST_CASE(FlagHearsChange) {
    Fixture f;
    f.file(".git/HEAD", "ref: refs/heads/main\n");
    int heard = 0;
    auto flag = f.disk.watch(f.tmp.path(".git/HEAD"), [&] { heard += 1; });
    f.tick();
    ZASSERT(heard == 0);

    f.rewrite(".git/HEAD", "ref: refs/heads/other\n");
    f.tick();
    ZASSERT(heard == 1);
    ZASSERT(flag->hash == llvm::xxh3_64bits("ref: refs/heads/other\n"));
    f.tick();
    ZASSERT(heard == 1);

    flag.reset();
    f.rewrite(".git/HEAD", "ref: refs/heads/main\n");
    f.tick();
    ZASSERT(heard == 1);
}

ZEST_CASE(EnvironmentInstallMakesDue) {
    // An install rewrites the environment's history: everything installed
    // in it falls due.
    Fixture f;
    f.file("env/conda-meta/history", "==> 1 <==\n");
    auto fid = f.file("env/include/a.h", "int a;\n");
    f.disk.add_package(f.identity("env/include"));
    auto hash = f.hash_of(fid);
    f.rewrite("env/include/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);

    // pixi rewrites the history with the same line every time.
    f.rewrite("env/conda-meta/history", "==> 1 <==\n");
    ZASSERT(f.tick() == llvm::SmallVector<Fid>{fid});
}

ZEST_CASE(ShadowReportsStaleTrust) {
    AnomalyCapture anomalies;
    Fixture f;
    f.disk.shadow = true;
    auto fid = f.file("pkg/a.h", "int a;\n");
    auto hash = f.hash_of(fid);
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    ZASSERT(anomalies.trapped.empty());

    f.rewrite("pkg/a.h", "int b;\n");
    ZASSERT(f.disk.check(fid, hash) == CheckResult::Fresh);
    ZEXPECT(anomalies.trapped == std::vector{logging::AnomalyId::StaleTrust});
}

ZEST_CASE(WatchedAliasRetargetAndEqualBytes) {
    Fixture f;
    auto lib1 = f.file("lib1.h", "inline int get() { return 1; }\n");
    auto lib2 = f.file("lib2.h", "inline int get() { return 1; }\n");
    f.tmp.mkdir("virtual");
    ZASSERT(!fs::create_symlink(f.tmp.path("lib1.h"), f.tmp.path("virtual/public.h")));

    auto link_spelling = Spelling::absolute(f.tmp.path("virtual/public.h"));
    auto [resolved, sp] = f.table.intern_spelling(link_spelling);
    ZASSERT(resolved == lib1);
    ZASSERT(sp.is_alias());

    f.disk.consumed_alias(sp, lib1);
    ZEXPECT(f.table.check_alias(sp, lib1) == lib1);
    ZEXPECT(f.disk.take_alias_changes().empty());

    // Retarget to a different file with identical bytes: fs::FileID still changes.
    ZASSERT(fs::remove(f.tmp.path("virtual/public.h")));
    ZASSERT(!fs::create_symlink(f.tmp.path("lib2.h"), f.tmp.path("virtual/public.h")));
    f.time += vfs::DiskState::workspace_policy.min;
    ZEXPECT(f.disk.tick(chrono::seconds(1)) == 1u);
    auto changes = f.disk.take_alias_changes();
    ZASSERT(changes.size() == 1u);
    ZEXPECT(changes[0] ==
            (vfs::AliasChange{.spelling = sp, .old_target = lib1, .new_target = lib2}));
    ZEXPECT(f.table.check_alias(sp, lib1) == lib2);

    // inputs_hold fails when an alias retargets, even under any_text.
    auto vid = f.table.intern_version(lib1, llvm::xxh3_64bits("inline int get() { return 1; }\n"));
    Inputs snap{
        {.file = lib1, .version = vid, .alias = sp}
    };
    ZEXPECT(!inputs_hold(f.table, snap, lib1));

    // Removing the symlink fires an AliasChange to invalid Fid.
    ZASSERT(fs::remove(f.tmp.path("virtual/public.h")));
    f.time += vfs::DiskState::workspace_policy.max;
    ZEXPECT(f.disk.tick(chrono::seconds(1)) == 1u);
    changes = f.disk.take_alias_changes();
    ZASSERT(changes.size() == 1u);
    ZEXPECT(changes[0] ==
            (vfs::AliasChange{.spelling = sp, .old_target = lib2, .new_target = Fid{}}));
}

ZEST_CASE(WatchedDirectorySymlinkRetarget) {
    Fixture f;
    auto a1 = f.file("dir1/public.h", "int x = 1;\n");
    auto a2 = f.file("dir2/public.h", "int x = 2;\n");
    ZASSERT(!fs::create_directory_symlink(f.tmp.path("dir1"), f.tmp.path("virtual")));

    auto [resolved, sp] =
        f.table.intern_spelling(Spelling::absolute(f.tmp.path("virtual/public.h")));
    ZASSERT(resolved == a1);
    ZASSERT(sp.is_alias());
    f.disk.consumed_alias(sp, a1);
    ZEXPECT(f.table.check_alias(sp, a1) == a1);

    ZASSERT(fs::remove(f.tmp.path("virtual")));
    ZASSERT(!fs::create_directory_symlink(f.tmp.path("dir2"), f.tmp.path("virtual")));
    f.time += vfs::DiskState::workspace_policy.min;
    ZEXPECT(f.disk.tick(chrono::seconds(1)) == 1u);
    auto changes = f.disk.take_alias_changes();
    ZASSERT(changes.size() == 1u);
    ZEXPECT(changes[0] == (vfs::AliasChange{.spelling = sp, .old_target = a1, .new_target = a2}));
}

ZEST_CASE(WatchedAliasHardlinkRetarget) {
    Fixture f;
    auto a = f.file("a.h", "inline int get() { return 1; }\n");
    ZASSERT(!fs::create_hard_link(f.tmp.path("a.h"), f.tmp.path("b.h")));
    auto b = f.table.intern(Spelling::absolute(f.tmp.path("b.h")));
    ZASSERT(a != b);
    f.tmp.mkdir("virtual");
    ZASSERT(!fs::create_symlink(f.tmp.path("a.h"), f.tmp.path("virtual/public.h")));

    auto [resolved, sp] =
        f.table.intern_spelling(Spelling::absolute(f.tmp.path("virtual/public.h")));
    ZASSERT(resolved == a);
    ZASSERT(sp.is_alias());
    f.disk.consumed_alias(sp, a);
    ZEXPECT(f.table.check_alias(sp, a) == a);

    // Retarget to hardlink b.h: same FileID, links > 1, must still fire.
    ZASSERT(fs::remove(f.tmp.path("virtual/public.h")));
    ZASSERT(!fs::create_symlink(f.tmp.path("b.h"), f.tmp.path("virtual/public.h")));
    f.time += vfs::DiskState::workspace_policy.min;
    ZEXPECT(f.disk.tick(chrono::seconds(1)) == 1u);
    auto changes = f.disk.take_alias_changes();
    ZASSERT(changes.size() == 1u);
    ZEXPECT(changes[0] == (vfs::AliasChange{.spelling = sp, .old_target = a, .new_target = b}));
}

ZEST_CASE(WatchedAliasRenameAndRecreateEqualBytes) {
    Fixture f;
    auto old_target = f.file("old/public.h", "inline int get() { return 1; }\n");
    f.tmp.mkdir("virtual");
    ZASSERT(!fs::create_symlink(f.tmp.path("old/public.h"), f.tmp.path("virtual/public.h")));

    auto [resolved, sp] =
        f.table.intern_spelling(Spelling::absolute(f.tmp.path("virtual/public.h")));
    ZASSERT(resolved == old_target);
    f.disk.consumed_alias(sp, old_target);
    ZEXPECT(f.table.check_alias(sp, old_target) == old_target);

    // Rename old -> new, recreate old/public.h with equal bytes, and retarget
    // virtual/public.h -> new/public.h: FileID of the followed file stays equal
    // and links == 1, yet canonical target moved to new/public.h.
    ZASSERT(!fs::rename(f.tmp.path("old"), f.tmp.path("new")));
    f.tmp.touch("old/public.h", "inline int get() { return 1; }\n");
    ZASSERT(fs::remove(f.tmp.path("virtual/public.h")));
    ZASSERT(!fs::create_symlink(f.tmp.path("new/public.h"), f.tmp.path("virtual/public.h")));
    auto new_target = f.table.intern(Spelling::absolute(f.tmp.path("new/public.h")));
    ZASSERT(new_target != old_target);

    f.time += vfs::DiskState::workspace_policy.min;
    ZEXPECT(f.disk.tick(chrono::seconds(1)) == 1u);
    auto changes = f.disk.take_alias_changes();
    ZASSERT(changes.size() == 1u);
    ZEXPECT(changes[0] ==
            (vfs::AliasChange{.spelling = sp, .old_target = old_target, .new_target = new_target}));
}

};  // ZEST_SUITE(DiskState)

}  // namespace

}  // namespace clice::testing
