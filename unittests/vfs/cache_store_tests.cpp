module;

#ifndef _WIN32
#include <unistd.h>
#endif

module clice;

import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.cache_store;

namespace clice::testing {

namespace {

constexpr std::uint32_t version = 1;

/// A pid no real process can have (Linux pid_max is 4194304; Windows
/// pids are multiples of 4), so its directories always look dead.
constexpr const char* dead_pid = "999999999";

CacheStore open_store(const TempDir& tmp, std::uint32_t ver = version) {
    auto store = CacheStore::open(tmp.path("root/cache"), ver);
    ZASSERT(store.has_value());
    return std::move(*store);
}

void register_lru(CacheStore& store, std::uint64_t max_bytes = 0) {
    store.register_namespace({.name = "pch", .extension = ".pch", .max_bytes = max_bytes});
}

void register_paired(CacheStore& store, std::uint64_t max_bytes = 0) {
    store.register_namespace(
        {.name = "pch", .extension = ".pch", .aux_extension = ".pch.idx", .max_bytes = max_bytes});
}

/// Run a full two-phase aux write with the given content.
std::string
    put_aux(CacheStore& store, llvm::StringRef ns, llvm::StringRef key, llvm::StringRef content) {
    auto pending = store.begin_store_aux(ns, key);
    ZASSERT(!fs::write_file(pending.tmp_path, content));
    auto committed = store.commit(std::move(pending));
    ZASSERT(committed.has_value());
    return *committed;
}

/// Run a full two-phase write with the given content.
std::string
    put(CacheStore& store, llvm::StringRef ns, llvm::StringRef key, llvm::StringRef content) {
    auto pending = store.begin_store(ns, key);
    ZASSERT(!fs::write_file(pending.tmp_path, content));
    auto committed = store.commit(std::move(pending));
    ZASSERT(committed.has_value());
    return *committed;
}

ZEST_SUITE(CacheStore) {

ZEST_CASE(StoreAndLookup) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    ZASSERT(!store.lookup("pch", "k1").has_value());

    auto path = put(store, "pch", "k1", "blob content");

    auto hit = store.lookup("pch", "k1");
    ZASSERT(hit);
    ZASSERT(*hit == path);
    ZASSERT(read_file(*hit).value_or("") == "blob content");

    // The blob was committed into the versioned namespace directory.
    ZASSERT(llvm::StringRef(path).contains("v1"));
    ZASSERT(llvm::StringRef(path).ends_with("k1.pch"));
}

ZEST_CASE(RootIgnoreMarkers) {
    TempDir tmp;
    auto store = open_store(tmp);

    // Opening alone marks nothing: the root may be a user-configured,
    // shared directory.
    ZASSERT(!fs::exists(tmp.path("root/.gitignore")));

    CacheStore::write_ignore_markers(tmp.path("root"));

    // clice.toml stays visible: the root doubles as .clice/clice.toml.
    ZASSERT(read_file(tmp.path("root/.gitignore")).value_or("") == "*\n!clice.toml\n");
    auto tag = read_file(tmp.path("root/CACHEDIR.TAG")).value_or("");
    ZASSERT(llvm::StringRef(tag).starts_with("Signature: 8a477f597d28d172789f06886806bc55"));
}

ZEST_CASE(MarkersCreateRoot) {
    TempDir tmp;

    // Sessions mark the defaulted root before anything else creates it.
    CacheStore::write_ignore_markers(tmp.path("fresh"));

    ZASSERT(read_file(tmp.path("fresh/.gitignore")).value_or("") == "*\n!clice.toml\n");
    ZASSERT(fs::exists(tmp.path("fresh/CACHEDIR.TAG")));
}

ZEST_CASE(IgnoreMarkersPreserved) {
    TempDir tmp;
    { auto store = open_store(tmp); }
    ZASSERT(!fs::write_file(tmp.path("root/.gitignore"), "custom\n"));

    CacheStore::write_ignore_markers(tmp.path("root"));
    ZASSERT(read_file(tmp.path("root/.gitignore")).value_or("") == "custom\n");
    ZASSERT(fs::exists(tmp.path("root/CACHEDIR.TAG")));
}

ZEST_CASE(OldMarkerRewritten) {
    // A marker written before the project's file was named clice.toml is
    // the one whose rule would hide it.
    TempDir tmp;
    { auto store = open_store(tmp); }
    ZASSERT(!fs::write_file(tmp.path("root/.gitignore"), "*\n!config.toml\n"));

    CacheStore::write_ignore_markers(tmp.path("root"));
    ZASSERT(read_file(tmp.path("root/.gitignore")).value_or("") == "*\n!clice.toml\n");
}

ZEST_CASE(DropRemovesTmp) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    // Self-cleaning is the abort: an entry destroyed without being
    // committed removes its tmp file — including when a cancellation
    // destroys the owning coroutine frame without resuming it.
    std::string tmp_path;
    {
        auto pending = store.begin_store("pch", "k1");
        ZASSERT(!fs::write_file(pending.tmp_path, "junk"));
        tmp_path = pending.tmp_path;
    }

    ZASSERT(!fs::exists(tmp_path));
    ZASSERT(!store.lookup("pch", "k1").has_value());

    // A moved-from entry no longer owns the tmp file.
    auto pending = store.begin_store("pch", "k2");
    ZASSERT(!fs::write_file(pending.tmp_path, "junk"));
    auto second = pending.tmp_path;
    {
        auto moved = std::move(pending);
        ZASSERT(fs::exists(second));
    }
    ZASSERT(!fs::exists(second));

    // Move assignment cleans the destination's own tmp before adopting.
    auto lhs = store.begin_store("pch", "k3");
    auto rhs = store.begin_store("pch", "k4");
    ZASSERT(!fs::write_file(lhs.tmp_path, "junk"));
    ZASSERT(!fs::write_file(rhs.tmp_path, "junk"));
    auto third = lhs.tmp_path;
    auto fourth = rhs.tmp_path;
    lhs = std::move(rhs);
    ZASSERT(!fs::exists(third));
    ZASSERT(fs::exists(fourth));
}

ZEST_CASE(TransferRemovedOnDrop) {
    TempDir tmp;
    auto store = open_store(tmp);

    std::string tmp_path;
    {
        auto transfer = store.begin_transfer();
        auto other = store.begin_transfer();
        ZEXPECT(transfer.tmp_path != other.tmp_path);
        ZASSERT(!fs::write_file(transfer.tmp_path, "index"));
        ZEXPECT(store.pending_tmp_files() == 1);
        tmp_path = transfer.tmp_path;
    }
    ZEXPECT(!fs::exists(tmp_path));
    ZEXPECT(store.pending_tmp_files() == 0);
}

ZEST_CASE(CommitWithoutWriteFails) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    auto pending = store.begin_store("pch", "k1");
    ZASSERT(!store.commit(std::move(pending)).has_value());
}

ZEST_CASE(SurvivesReopen) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "persisted");
        store.shutdown();
    }

    auto store = open_store(tmp);
    register_lru(store);
    auto hit = store.lookup("pch", "k1");
    ZASSERT(hit);
    ZASSERT(read_file(*hit).value_or("") == "persisted");
}

ZEST_CASE(VersionBumpDiscards) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "old version blob");
        store.shutdown();
    }

    auto store = open_store(tmp, version + 1);
    register_lru(store);
    ZASSERT(!store.lookup("pch", "k1").has_value());
    ZASSERT(!fs::exists(tmp.path("root/cache/v1")));
}

ZEST_CASE(LiveLayoutKept) {
    TempDir tmp;
    // A clice of another version is live inside v1 (our own pid stands in
    // for its `tmp/{pid}` marker): the removal pass must not delete the cache out
    // from under it.
    auto self = std::to_string(sys::pid());
    tmp.touch("root/cache/v1/tmp/" + self + "/0.pch");
    tmp.touch("root/cache/v1/pch/k1.pch", "live");

    auto store = open_store(tmp, version + 1);
    ZASSERT(fs::exists(tmp.path("root/cache/v1/pch/k1.pch")));
}

ZEST_CASE(CrashedLayoutDiscarded) {
    TempDir tmp;
    // A crashed old-version instance leaves its `tmp/{pid}` behind; a dead
    // pid does not hold the layout alive.
    tmp.touch(std::string("root/cache/v1/tmp/") + dead_pid + "/0.pch");

    auto store = open_store(tmp, version + 1);
    ZASSERT(!fs::exists(tmp.path("root/cache/v1")));
}

ZEST_CASE(LegacyLayoutDiscarded) {
    TempDir tmp;
    // Pre-versioning layout: blobs and metadata directly under cache/.
    tmp.touch("root/cache/cache.json", "{}");
    tmp.touch("root/cache/pch/deadbeef.pch", "old");

    auto store = open_store(tmp);
    ZASSERT(!fs::exists(tmp.path("root/cache/cache.json")));
    ZASSERT(!fs::exists(tmp.path("root/cache/pch")));
}

#ifndef _WIN32
ZEST_CASE(SymlinkNotFollowed) {
    TempDir tmp;
    tmp.touch("outside/keep.txt", "data");
    tmp.mkdir("root/cache");
    // A stale entry that is a symlink to data outside the cache root: the
    // version removal must unlink it without recursing into the target.
    [[maybe_unused]] auto linked =
        ::symlink(tmp.path("outside").c_str(), tmp.path("root/cache/v0").c_str());

    auto store = open_store(tmp);
    ZASSERT(!fs::exists(tmp.path("root/cache/v0")));
    ZASSERT(fs::exists(tmp.path("outside/keep.txt")));
}
#endif

ZEST_CASE(LruEviction) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store, 25);  // fits two 10-byte blobs, not three

    put(store, "pch", "a", "aaaaaaaaaa");
    put(store, "pch", "b", "bbbbbbbbbb");

    // Touch "a" so "b" becomes the coldest entry.
    ZASSERT(store.lookup("pch", "a"));

    put(store, "pch", "c", "cccccccccc");

    ZASSERT(store.lookup("pch", "a"));
    ZASSERT(!store.lookup("pch", "b").has_value());
    ZASSERT(store.lookup("pch", "c"));

    // The eviction is reported exactly once: owners of derived in-memory
    // state drain the record on their own loop, and a second drain must
    // not replay it.
    auto evicted = store.take_evictions();
    ZASSERT(evicted.size() == 1U);
    ZASSERT(evicted[0].ns == std::string("pch"));
    ZASSERT(evicted[0].key == std::string("b"));
    ZASSERT(store.take_evictions().empty());
}

ZEST_CASE(FreshCommitNotEvicted) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store, 5);  // smaller than a single blob

    auto path = put(store, "pch", "big", "0123456789");
    ZASSERT(fs::exists(path));
    ZASSERT(store.lookup("pch", "big"));
}

ZEST_CASE(LruStaleBlobReplaced) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    // Even LRU keys are not fully content-addressed (dependency edits
    // change PCH content without changing the key input): on a rename
    // collision with DIFFERENT content the stale blob must be replaced,
    // never kept.  Squat the path to force the collision portably.
    tmp.mkdir("root/cache/v1/pch/k1.pch");
    auto path = put(store, "pch", "k1", "fresh");
    ZASSERT(read_file(path).value_or("") == "fresh");
    ZASSERT(store.lookup("pch", "k1"));
}

ZEST_CASE(CommitFailureReported) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    // A non-empty directory can neither be renamed over nor removed: the
    // commit must report the failure, not silently report the data is stored.
    tmp.touch("root/cache/v1/pch/k1.pch/squatter", "x");
    auto pending = store.begin_store("pch", "k1");
    ZASSERT(!fs::write_file(pending.tmp_path, "dropped"));
    ZASSERT(!store.commit(std::move(pending)).has_value());
    ZASSERT(!store.lookup("pch", "k1").has_value());
}

ZEST_CASE(InvalidateRemovesBlob) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    auto path = put(store, "pch", "k1", "blob");
    store.invalidate("pch", "k1");

    ZASSERT(!store.lookup("pch", "k1").has_value());
    ZASSERT(!fs::exists(path));
}

ZEST_CASE(InvalidateMappedBlob) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    auto path = put(store, "pch", "k1", std::string(64 * 1024, 'x'));
    auto mapped = fs::File::open(path).and_then(fs::Mapping::map);
    ZASSERT(mapped);

    store.invalidate("pch", "k1");

    ZASSERT(!fs::exists(path));
    ZASSERT(mapped->bytes().back() == 'x');
}

ZEST_CASE(MissingManifestRescans) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "scanned blob");
        store.shutdown();
    }

    fs::remove(tmp.path("root/cache/v1/manifest.json"));
    ZASSERT(!fs::exists(tmp.path("root/cache/v1/manifest.json")));

    auto store = open_store(tmp);
    register_lru(store);
    auto hit = store.lookup("pch", "k1");
    ZASSERT(hit);
    ZASSERT(read_file(*hit).value_or("") == "scanned blob");
}

ZEST_CASE(CorruptManifestRescans) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "scanned blob");
        store.shutdown();
    }

    tmp.touch("root/cache/v1/manifest.json", "this is not json {{{");

    auto store = open_store(tmp);
    register_lru(store);
    ZASSERT(store.lookup("pch", "k1"));
}

ZEST_CASE(UncheckpointedBlobAdopted) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "checkpointed");
        store.shutdown();
    }

    // Simulate a crash after commit but before checkpoint: a blob exists
    // on disk that the manifest has never heard of.
    tmp.touch("root/cache/v1/pch/orphan.pch", "uncheckpointed");

    auto store = open_store(tmp);
    register_lru(store);
    ZASSERT(store.lookup("pch", "k1"));
    ZASSERT(store.lookup("pch", "orphan"));
}

ZEST_CASE(DeadInstanceTmpRemoved) {
    TempDir tmp;
    tmp.touch(std::string("root/cache/v1/tmp/") + dead_pid + "/0.pch", "leftover");

    auto store = open_store(tmp);
    ZASSERT(!fs::exists(tmp.path(std::string("root/cache/v1/tmp/") + dead_pid)));
}

ZEST_CASE(ShutdownRemovesOwnTmp) {
    TempDir tmp;
    auto pid = std::to_string(sys::pid());
    {
        auto store = open_store(tmp);
        register_lru(store);
        ZASSERT(fs::exists(tmp.path("root/cache/v1/tmp/" + pid)));
        store.shutdown();
    }
    ZASSERT(!fs::exists(tmp.path("root/cache/v1/tmp/" + pid)));
}

ZEST_CASE(CommitOverwriteSameKey) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store, 20);

    // Keys are mutable (not fully content-addressed): a rewrite of the
    // same key serves the new content, never the old blob.
    put(store, "pch", "k1", "first");
    auto path = put(store, "pch", "k1", "second");
    ZASSERT(read_file(path).value_or("") == "second");

    // total_size must account for replacement, not accumulate: correct
    // accounting gives 6 + 10 = 16 <= 20 (no eviction); accumulating the
    // replaced 5 bytes would give 21 > 20 and evict k1.
    put(store, "pch", "x", "xxxxxxxxxx");
    ZASSERT(store.lookup("pch", "k1"));
    ZASSERT(store.lookup("pch", "x"));
}

ZEST_CASE(ManifestAtimePersisted) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "a", "aaaaaaaaaa");
        put(store, "pch", "b", "bbbbbbbbbb");
        // Touch "a" after both writes so only the manifest knows it is the
        // hotter entry — the mtime fallback would conclude the opposite.
        ZASSERT(store.lookup("pch", "a"));
        store.shutdown();
    }

    // Reopen with a budget that forces one eviction at registration.
    auto store = open_store(tmp);
    register_lru(store, 15);
    ZASSERT(store.lookup("pch", "a"));
    ZASSERT(!store.lookup("pch", "b").has_value());
}

ZEST_CASE(CheckpointAutoTriggers) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);

    // Enough commits to cross the internal change threshold; the manifest
    // must appear without an explicit checkpoint() or shutdown().
    for(int i = 0; i < 16; i += 1) {
        put(store, "pch", std::format("k{}", i), "blob");
    }
    auto manifest = read_file(tmp.path("root/cache/v1/manifest.json"));
    ZASSERT(manifest);
    ZASSERT(llvm::StringRef(*manifest).contains("k0"));
}

ZEST_CASE(PairStoreAndLookup) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_paired(store);

    // A primary alone is an incomplete pair: lookup serves it, lookup_aux
    // must miss.
    put(store, "pch", "k1", "primary blob");
    ZASSERT(store.lookup("pch", "k1"));
    ZASSERT(!store.lookup_aux("pch", "k1").has_value());

    auto aux_path = put_aux(store, "pch", "k1", "aux blob");
    ZASSERT(llvm::StringRef(aux_path).ends_with(".pch.idx"));

    auto hit = store.lookup_aux("pch", "k1");
    ZASSERT(hit);
    ZASSERT(read_file(*hit).value_or("") == "aux blob");
}

ZEST_CASE(AuxWithoutPrimaryFails) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_paired(store);

    auto pending = store.begin_store_aux("pch", "ghost");
    ZASSERT(!fs::write_file(pending.tmp_path, "orphan"));
    ZASSERT(!store.commit(std::move(pending)).has_value());
    ZASSERT(!store.lookup_aux("pch", "ghost").has_value());
}

ZEST_CASE(PrimaryRecommitResetsAux) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_paired(store);

    put(store, "pch", "k1", "old primary");
    auto aux_path = put_aux(store, "pch", "k1", "old aux");

    // Republishing the primary must drop the stale aux: yesterday's aux
    // next to today's primary would be a silent mismatch.
    put(store, "pch", "k1", "new primary");
    ZASSERT(!store.lookup_aux("pch", "k1").has_value());
    ZASSERT(!read_file(aux_path).has_value());

    put_aux(store, "pch", "k1", "new aux");
    ZASSERT(store.lookup_aux("pch", "k1"));
}

ZEST_CASE(PairEvictedTogether) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_paired(store, 25);

    put(store, "pch", "k1", "aaaaaaaaaa");
    auto aux_path = put_aux(store, "pch", "k1", "aaaaaaaaaa");

    // The pair counts as one 20-byte entry; the next 10-byte pair pushes
    // the total over budget and k1 must vanish whole — both files.
    put(store, "pch", "k2", "bbbbb");
    put_aux(store, "pch", "k2", "bbbbb");

    ZASSERT(!store.lookup("pch", "k1").has_value());
    ZASSERT(!store.lookup_aux("pch", "k1").has_value());
    ZASSERT(!read_file(aux_path).has_value());
    ZASSERT(store.lookup("pch", "k2"));
    ZASSERT(store.lookup_aux("pch", "k2"));
}

ZEST_CASE(PairSurvivesReopen) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_paired(store);
        put(store, "pch", "k1", "primary");
        put_aux(store, "pch", "k1", "aux");
        store.shutdown();
    }

    auto store = open_store(tmp);
    register_paired(store);
    ZASSERT(store.lookup("pch", "k1"));
    auto hit = store.lookup_aux("pch", "k1");
    ZASSERT(hit);
    ZASSERT(read_file(*hit).value_or("") == "aux");
}

ZEST_CASE(StaleAuxDropped) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_paired(store);
        put(store, "pch", "k1", "primary");
        put_aux(store, "pch", "k1", "aux");
        store.shutdown();
    }

    // Residue of an aux removal that failed while the file was held open
    // (see reset_aux_locked): the primary was republished, the old aux
    // stayed behind. Pairs commit primary-first, so a legitimate aux is
    // never older than its primary — registration must not adopt this one.
    auto aux_path = tmp.path("root/cache/v1/pch/k1.pch.idx");
    ZASSERT(set_file_mtime(aux_path, file_mtime_ns(aux_path) - 3'600'000'000'000));

    auto store = open_store(tmp);
    register_paired(store);
    ZASSERT(store.lookup("pch", "k1"));
    ZASSERT(!store.lookup_aux("pch", "k1").has_value());
    ZASSERT(!read_file(aux_path).has_value());
}

ZEST_CASE(OrphanAuxRemoved) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_paired(store);
        store.shutdown();
    }

    // Crash residue: an aux blob whose primary is gone.  Registration must
    // remove it — nothing can ever reference it again.
    tmp.touch("root/cache/v1/pch/ghost.pch.idx", "orphan");

    auto store = open_store(tmp);
    register_paired(store);
    ZASSERT(!store.lookup_aux("pch", "ghost").has_value());
    ZASSERT(!read_file(tmp.path("root/cache/v1/pch/ghost.pch.idx")).has_value());
}

ZEST_CASE(InvalidateRemovesPair) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_paired(store);

    put(store, "pch", "k1", "primary");
    auto aux_path = put_aux(store, "pch", "k1", "aux");

    store.invalidate("pch", "k1");
    ZASSERT(!store.lookup("pch", "k1").has_value());
    ZASSERT(!store.lookup_aux("pch", "k1").has_value());
    ZASSERT(!read_file(aux_path).has_value());
}

ZEST_CASE(ReadOnlyRequiresStore) {
    TempDir tmp;
    // The parent directory alone (config resolution creates it eagerly)
    // must not pass for an existing store.
    tmp.touch("root/cache/marker", "");
    auto store = CacheStore::open(tmp.path("root/cache"), version, /*read_only=*/true);
    ZASSERT(!store.has_value());
    ZASSERT(store.error() == std::errc::no_such_file_or_directory);
}

ZEST_CASE(ReadOnlyTouchesNothing) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "blob");
        store.shutdown();
    }

    // A newer-version inspector must neither create its own directory nor
    // remove the older version a live server may still be using.
    auto store = CacheStore::open(tmp.path("root/cache"), version + 1, /*read_only=*/true);
    ZASSERT(!store.has_value());
    ZASSERT(!fs::exists(tmp.path("root/cache/v2")));

    auto reader = CacheStore::open(tmp.path("root/cache"), version, /*read_only=*/true);
    ZASSERT(reader);
    register_lru(*reader);
    ZASSERT(reader->lookup("pch", "k1"));
    auto pid = std::to_string(sys::pid());
    ZASSERT(!fs::exists(tmp.path("root/cache/v1/tmp/" + pid)));
}

ZEST_CASE(ReadOnlyNeverWrites) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "blob");
        store.shutdown();
    }
    auto manifest_before = read_file(tmp.path("root/cache/v1/manifest.json"));
    ZASSERT(manifest_before);

    auto reader = CacheStore::open(tmp.path("root/cache"), version, /*read_only=*/true);
    ZASSERT(reader);
    // A budget below the blob size must not evict at registration, an
    // invalidate must not delete the live server's blob, and the atime
    // bumps from lookups must not publish a manifest at shutdown — with
    // no tmp dir it would even be staged in the working directory.
    register_lru(*reader, 1);
    ZASSERT(reader->lookup("pch", "k1"));
    reader->invalidate("pch", "k1");
    reader->shutdown();

    ZASSERT(read_file(tmp.path("root/cache/v1/pch/k1.pch")).value_or("") == "blob");
    ZASSERT(read_file(tmp.path("root/cache/v1/manifest.json")).value_or("") == *manifest_before);
}

ZEST_CASE(UnusedEntriesGo) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "old", "used long ago");
        put(store, "pch", "new", "used just now");
        store.shutdown();
    }
    // The list of entries says "old" was last used in 1970; "new", missing
    // from it, when its file was written.
    tmp.touch("root/cache/v1/manifest.json", R"({"entries":[{"ns":"pch","key":"old","atime":1}]})");

    auto store = open_store(tmp);
    store.register_namespace({.name = "pch", .extension = ".pch", .max_unused = chrono::days(15)});
    ZEXPECT(!store.lookup("pch", "old"));
    ZEXPECT(!fs::exists(tmp.path("root/cache/v1/pch/old.pch")));
    ZEXPECT(store.lookup("pch", "new"));
    auto evicted = store.take_evictions();
    ZASSERT(evicted.size() == 1u);
    ZEXPECT(evicted[0].key == "old");
}

ZEST_CASE(FindIsNoUse) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "old", "used long ago");
        store.shutdown();
    }
    tmp.touch("root/cache/v1/manifest.json", R"({"entries":[{"ns":"pch","key":"old","atime":1}]})");
    {
        auto store = open_store(tmp);
        register_lru(store);
        ZEXPECT(store.find("pch", "old"));
        store.shutdown();
    }
    auto store = open_store(tmp);
    store.register_namespace({.name = "pch", .extension = ".pch", .max_unused = chrono::days(15)});
    ZEXPECT(!store.find("pch", "old"));
}

ZEST_CASE(StaleRemoved) {
    TempDir tmp;
    tmp.touch("root/cache/v1/pcm/M-k.pcm", "an earlier clice's");
    auto store = open_store(tmp);
    store.remove_stale("pcm");
    ZEXPECT(!fs::exists(tmp.path("root/cache/v1/pcm")));
}

#ifndef _WIN32
ZEST_CASE(StaleKeptWhileAnotherWorks) {
    TempDir tmp;
    // The parent process stands for an earlier clice serving from v1.
    tmp.touch("root/cache/v1/tmp/" + std::to_string(::getppid()) + "/0.pcm");
    tmp.touch("root/cache/v1/pcm/M-k.pcm", "an earlier clice's");
    auto store = open_store(tmp);
    store.remove_stale("pcm");
    ZEXPECT(fs::exists(tmp.path("root/cache/v1/pcm/M-k.pcm")));
}
#endif

ZEST_CASE(UnusedStoreRemoved) {
    TempDir tmp;
    {
        auto store = open_store(tmp);
        register_lru(store);
        put(store, "pch", "k1", "blob");
        store.shutdown();
    }
    // Used just now, then unused for longer than none at all.
    ZEXPECT(!CacheStore::remove_unused(tmp.path("root/cache"), chrono::days(15)));
    ZEXPECT(fs::exists(tmp.path("root/cache/v1/pch/k1.pch")));
    ZEXPECT(CacheStore::remove_unused(tmp.path("root/cache"), chrono::milliseconds(0)));
    ZEXPECT(!fs::exists(tmp.path("root/cache")));
}

ZEST_CASE(StoreInUseKept) {
    TempDir tmp;
    auto store = open_store(tmp);
    register_lru(store);
    put(store, "pch", "k1", "blob");
    ZEXPECT(!CacheStore::remove_unused(tmp.path("root/cache"), chrono::milliseconds(0)));
    ZEXPECT(store.lookup("pch", "k1"));
    ZEXPECT(fs::exists(tmp.path("root/cache/v1/pch/k1.pch")));
}

ZEST_CASE(NoStoreNotRemoved) {
    TempDir tmp;
    tmp.touch("other/v1/data", "another program's");
    ZEXPECT(!CacheStore::remove_unused(tmp.path("other"), chrono::milliseconds(0)));
    ZEXPECT(fs::exists(tmp.path("other/v1/data")));
}

};  // ZEST_SUITE(CacheStore)

}  // namespace

}  // namespace clice::testing
