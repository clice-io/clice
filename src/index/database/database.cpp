module clice;

import :index.database;
import :index.format;
import :support.logging;
import :support.text;
import :vfs.cache_store;
import :vfs.file_system;
import :vfs.path;

namespace clice::index {

namespace {

constexpr llvm::StringLiteral lmdb_file_name = "index.mdb";

constexpr std::size_t lmdb_small_mapsize = 256ull << 20;

/// Virtual reservation; pages materialize on use. On POSIX the file's
/// size tracks the data high-water mark, so the reservation is generous —
/// unless the address space is capped (`ulimit -v` on HPC and sandboxed
/// hosts), where it would not fit. On Windows the mapping extends the file
/// to the whole mapsize — a 64 GiB file (sparse or not) alarms users and
/// feeds backup and sync tools at its logical size. Either way the map
/// then starts small and grows on demand instead.
std::size_t default_mapsize() {
#ifdef _WIN32
    return lmdb_small_mapsize;
#else
    constexpr std::size_t generous = 64ull << 30;
    if(auto limit = sys::address_space_limit(); limit && *limit < 2 * generous) {
        return lmdb_small_mapsize;
    }
    return generous;
#endif
}

char kind_prefix(BlobKind kind) {
    switch(kind) {
        case BlobKind::Shard: return 'S';
        case BlobKind::InstantiationShard: return 'I';
        case BlobKind::TUManifest: return 'M';
        case BlobKind::Header: return 'H';
        case BlobKind::Path: return 'P';
        case BlobKind::Version: return 'V';
        case BlobKind::File: return 'F';
        case BlobKind::Dependents: return 'D';
        case BlobKind::Internals: return 'T';
        case BlobKind::Symbol: return 'Y';
        case BlobKind::SharedLocal: return 'L';
        case BlobKind::Members: return 'C';
        case BlobKind::PrecompiledRecords: return 'A';
        case BlobKind::ContextChoices: return 'X';
        case BlobKind::SearchSegment: return 'N';
    }
    std::unreachable();
}

llvm::SmallString<64> encode_key(BlobKind kind, llvm::StringRef key) {
    llvm::SmallString<64> encoded;
    encoded.push_back(kind_prefix(kind));
    encoded.append(key);
    return encoded;
}

/// The environment's self-description, stored under a key no kind prefix
/// can produce. LMDB files are not portable across word sizes or byte
/// orders and carry no schema of ours — any mismatch discards the whole
/// database (it is a rebuildable cache).
constexpr llvm::StringLiteral meta_key = "\xffmeta";
constexpr std::uint32_t lmdb_schema_version = 2;

struct MetaRecord {
    std::uint32_t schema = lmdb_schema_version;
    std::uint32_t word_bits = sizeof(std::size_t) * 8;
    std::uint32_t byte_order = 0x01020304;
};

// The record is compared with memcmp; padding or a surprising layout
// would poison every comparison.
static_assert(sizeof(MetaRecord) == 12 && std::has_unique_object_representations_v<MetaRecord>);

MDB_val to_val(llvm::StringRef bytes) {
    return {bytes.size(), const_cast<char*>(bytes.data())};
}

/// Readers are short-lived commands that may have been killed; a dead
/// one's slot pins its snapshot and the map only grows until it is cleared.
void clear_dead_readers(MDB_env* env) {
    int dead = 0;
    mdb_reader_check(env, &dead);
    if(dead != 0) {
        LOG_DEBUG("Freed {} reader slots that exited processes left in the index database", dead);
    }
}

// MDB_PAGE_NOTFOUND is not a key miss: a page the B-tree references is
// absent from the file, which LMDB documents as corruption.
bool is_corruption(int rc) {
    return rc == MDB_CORRUPTED || rc == MDB_INVALID || rc == MDB_VERSION_MISMATCH ||
           rc == MDB_PAGE_NOTFOUND;
}

void remove_database_files(llvm::StringRef path) {
    fs::remove(path);
    fs::remove(path.str() + "-lock");
}

/// The environment settings every open of the file uses.
void configure(MDB_env* env, std::size_t mapsize) {
    mdb_env_set_mapsize(env, mapsize);
    // Every `clice query` beside a server holds a slot while it runs;
    // LMDB's default of 126 is within reach of an agent's parallel calls.
    mdb_env_set_maxreaders(env, 1024);
}

constexpr unsigned lmdb_flags = MDB_NOSUBDIR | MDB_NOTLS;

/// The `-open` file beside the database: every process holding the
/// database open but its writer locks it shared, and the writer locks it
/// exclusively to swap in a compact copy. The locks belong to the open file, not to
/// the process (flock, LockFileEx), so two handles of one process exclude
/// each other as two processes do. The file is never removed: a process
/// locking a new one would not exclude the holders of the old.
class OpenLock {
public:
    enum class Kind : std::uint8_t {
        Shared,
        Exclusive,
    };

    /// Lock the file of the database at `path`, creating it; `wait` for a
    /// conflicting lock to go, else fail at once. None when the lock is
    /// held elsewhere or the file cannot be opened.
    static std::optional<OpenLock> acquire(llvm::StringRef path, Kind kind, bool wait) {
        auto name = path.str() + "-open";
        auto file = fs::File::open(name, {.read = true, .write = true, .create = true});
        // A reader may not write the directory of a database it can read;
        // the writer created the file then.
        if(!file) {
            file = fs::File::open(name);
        }
        if(!file) {
            return std::nullopt;
        }
        bool exclusive = kind == Kind::Exclusive;
        if(wait) {
            if(exclusive ? file->lock() : file->lock_shared()) {
                return std::nullopt;
            }
        } else if(auto taken = exclusive ? file->try_lock() : file->try_lock_shared();
                  !taken || !*taken) {
            return std::nullopt;
        }
        return OpenLock(std::move(*file));
    }

private:
    explicit OpenLock(fs::File file) : file(std::move(file)) {}

    fs::File file;
};

/// Whether a process outside the `-open` file's protocol (an older clice)
/// has the database at `path` open: every LMDB opener holds a lock on the
/// first byte of the `-lock` file. On POSIX it is a record lock, which
/// belongs to the process: asked only while this process has the database
/// closed, as closing any descriptor of a file drops the process's record
/// locks on it.
bool opened_elsewhere(llvm::StringRef path) {
    auto file = fs::File::open(path.str() + "-lock", {.read = true, .write = true});
    if(!file) {
        return false;
    }
    auto held = file->range_locked(0, 1);
    return held && *held;
}

/// The file's length against the length its newest meta page guarantees:
/// every page up to the last one it declares.
struct Coverage {
    std::uint64_t length;
    std::uint64_t declared;
};

Coverage coverage(MDB_env* env) {
    MDB_envinfo info;
    mdb_env_info(env, &info);
    MDB_stat db_stat;
    mdb_env_stat(env, &db_stat);
    std::uint64_t declared = (static_cast<std::uint64_t>(info.me_last_pgno) + 1) * db_stat.ms_psize;
    mdb_filehandle_t fd;
    mdb_env_get_fd(env, &fd);
    auto status = fs::File::borrow(fd).status();
    return {status ? status->size : 0, declared};
}

/// LMDB reads the file through a shared mapping, so a page referenced
/// past the end of a truncated file faults (SIGBUS) instead of failing
/// the read. A healthy file can be short too — a commit never writes the
/// tail pages it allocated and freed again, and nothing references them —
/// so the length alone cannot tell damage from health. Writers keep the
/// file covering every declared page, zero-filling the gap: a healthy
/// tree never reads those pages, and a damaged one reads zeros instead of
/// faulting — a tree page as MDB_CORRUPTED, which the repair path
/// handles, a blob as bytes its format check rejects. Read-only openers
/// rely on it and take a short file for damage; a file written before
/// this rule existed reads as damaged until a writer opens it. The write
/// transaction keeps every other writer from growing the file meanwhile.
int cover_declared_pages(MDB_env* env) {
#ifdef _WIN32
    // A writable mapping extends the file to the whole map size.
    return 0;
#else
    MDB_txn* txn = nullptr;
    if(int rc = mdb_txn_begin(env, nullptr, 0, &txn)) {
        return rc;
    }
    int rc = 0;
    if(auto [length, declared] = coverage(env); length < declared) {
        mdb_filehandle_t fd;
        mdb_env_get_fd(env, &fd);
        if(auto error = fs::File::borrow(fd).resize(declared)) {
            rc = error.value();
        }
    }
    mdb_txn_abort(txn);
    return rc;
#endif
}

/// Why mapping `extra` more bytes would fail, if it would: past the
/// address space cap (`ulimit -v`), or past the free disk a Windows file
/// without sparse support allocates the whole mapping from.
std::optional<std::string> growth_refused(MDB_env* env, std::uint64_t extra) {
#ifdef _WIN32
    mdb_filehandle_t fd;
    mdb_env_get_fd(env, &fd);
    if(auto sparse = fs::File::borrow(fd).is_sparse(); sparse && *sparse) {
        return std::nullopt;
    }
    const char* path = nullptr;
    mdb_env_get_path(env, &path);
    auto space = fs::volume(path::parent(path));
    if(space && space->available < extra) {
        return std::format("{} free on its volume, which does not support sparse files",
                           format_bytes(space->available));
    }
    return std::nullopt;
#else
    auto limit = sys::address_space_limit();
    if(!limit) {
        return std::nullopt;
    }
    auto stats = sys::process_stats();
    std::uint64_t used = stats ? stats->address_space : 0;
    if(used + extra > *limit) {
        return std::format("the address space is capped at {} (ulimit -v)", format_bytes(*limit));
    }
    return std::nullopt;
#endif
}

/// Without the sparse attribute Windows backs the whole mapsize with real
/// disk (CreateFileMapping allocates eagerly), so the file is marked
/// sparse before LMDB first maps it. Best effort: on a volume without
/// sparse support each mapsize is simply committed up front, which the
/// small default keeps tolerable.
void make_sparse(llvm::StringRef path) {
    if(auto file = fs::File::open(path, {.read = true, .write = true, .create = true})) {
        file->set_sparse();
    }
}

/// Why the disk under the database at `path` has no room for the lock
/// file LMDB creates beside it; none when it has. LMDB sizes that file with
/// ftruncate and maps it, so on a full disk its first write is a SIGBUS,
/// not an error: as much is written for real first, then removed.
std::error_code check_room_for_lock(llvm::StringRef path) {
    auto probe = path.str() + "-probe";
    auto file = fs::File::open(probe, {.write = true, .create = true, .truncate = true});
    if(!file) {
        return file.error();
    }
    // Over the lock file of 1024 readers (configure), 64 bytes each.
    auto error = file->write(std::string(256 * 1024, '\0'));
    file->close();
    fs::remove(probe);
    return error;
}

class LmdbDatabase final : public BlobDatabase {
public:
    LmdbDatabase(MDB_env* env,
                 MDB_dbi dbi,
                 MDB_txn* txn,
                 std::string path,
                 std::optional<OpenLock> open_lock) :
        env(env), dbi(dbi), txn(txn), path(std::move(path)), open_lock(std::move(open_lock)) {}

    bool read_only() const override {
        return open_lock.has_value();
    }

    bool snapshot_stale() const override {
        if(!read_only()) {
            return false;
        }
        MDB_envinfo info;
        if(mdb_env_info(env, &info) != 0 || info.me_last_txnid != mdb_txn_id(txn)) {
            return true;
        }
        mdb_filehandle_t fd;
        if(mdb_env_get_fd(env, &fd) != 0) {
            return false;
        }
        auto opened = fs::File::borrow(fd).status();
        auto on_disk = fs::status(path);
        return !on_disk || (opened && on_disk->id != opened->id);
    }

    ~LmdbDatabase() override {
        retire_old_snapshot();
        mdb_txn_abort(txn);
        mdb_env_close(env);
        // Condemned = corruption observed at read time; deleting under the
        // writer lock lets the next open start from an empty database.
        if(condemned) {
            remove_database_files(path);
        }
        // A shrink cancelled between the copy and the swap leaves its copy.
        if(!read_only()) {
            fs::remove(path + "-compact");
        }
    }

    ReadBlob read(BlobKind kind, llvm::StringRef key) override {
        auto encoded = encode_key(kind, key);
        auto mk = to_val(encoded);
        MDB_val value;
        if(int rc = mdb_get(txn, dbi, &mk, &value)) {
            note_error(rc);
            return {};
        }
        return blob_of(value);
    }

    bool contains(BlobKind kind, llvm::StringRef key) override {
        auto encoded = encode_key(kind, key);
        auto mk = to_val(encoded);
        MDB_val value;
        // Any error other than "not found" counts as present-but-unreadable;
        // the loader reads corrupted() to decide rebuild vs touch-nothing.
        int rc = mdb_get(txn, dbi, &mk, &value);
        note_error(rc);
        return rc != MDB_NOTFOUND;
    }

    std::expected<void, std::string> write(llvm::ArrayRef<Blob> puts,
                                           llvm::ArrayRef<BlobKey> removes) override {
        // The grow request answers the last write alone.
        map_full.store(false, std::memory_order_relaxed);
        auto fail_all = [&](int rc, llvm::StringRef stage) -> std::expected<void, std::string> {
            note_error(rc);
            if(rc == MDB_MAP_FULL) {
                map_full.store(true, std::memory_order_relaxed);
                auto [size, grown] = growth();
                if(auto refused = growth_refused(env, grown - size)) {
                    return std::unexpected(
                        std::format("it cannot grow to {}: {}", format_bytes(grown), *refused));
                }
            }
            return std::unexpected(std::format("{} failed: {}", stage, mdb_strerror(rc)));
        };
        clear_dead_readers(env);
        MDB_txn* wtxn = nullptr;
        if(int rc = mdb_txn_begin(env, nullptr, 0, &wtxn)) {
            return fail_all(rc, "begin");
        }
        for(auto& blob: puts) {
            auto encoded = encode_key(blob.kind, blob.key);
            auto mk = to_val(encoded);
            auto mv = to_val(as_chars(blob.bytes));
            if(int rc = mdb_put(wtxn, dbi, &mk, &mv, 0)) {
                mdb_txn_abort(wtxn);
                return fail_all(rc, "put");
            }
        }
        for(auto& [kind, key]: removes) {
            auto encoded = encode_key(kind, key);
            auto mk = to_val(encoded);
            if(int rc = mdb_del(wtxn, dbi, &mk, nullptr); rc != 0 && rc != MDB_NOTFOUND) {
                mdb_txn_abort(wtxn);
                return fail_all(rc, "del");
            }
        }
        if(int rc = mdb_txn_commit(wtxn)) {
            return fail_all(rc, "commit");
        }
        if(int rc = cover_declared_pages(env)) {
            LOG_WARN("Cannot extend the index database over its pages: {}", mdb_strerror(rc));
        }
        return {};
    }

    void for_each_key(BlobKind kind, llvm::function_ref<void(llvm::StringRef)> fn) override {
        scan(kind, [&](llvm::StringRef key, const MDB_val&) {
            fn(key);
            return true;
        });
    }

    void for_each(BlobKind kind, llvm::function_ref<bool(llvm::StringRef, ReadBlob)> fn) override {
        scan(kind,
             [&](llvm::StringRef key, const MDB_val& value) { return fn(key, blob_of(value)); });
    }

    std::uint32_t count(BlobKind kind) override {
        std::uint32_t count = 0;
        scan(kind, [&](llvm::StringRef, const MDB_val&) {
            count += 1;
            return true;
        });
        return count;
    }

    std::expected<std::uint64_t, std::string> advance_read_snapshot() override {
        MDB_txn* fresh = nullptr;
        if(int rc = mdb_txn_begin(env, nullptr, MDB_RDONLY, &fresh)) {
            note_error(rc);
            return std::unexpected(std::string(mdb_strerror(rc)));
        }
        outstanding.push_back(txn);
        txn = fresh;
        generation += 1;
        return generation;
    }

    void retire_old_snapshot() override {
        for(auto* old: outstanding) {
            mdb_txn_abort(old);
        }
        outstanding.clear();
    }

    Growth grow() override {
        if(!map_full.load(std::memory_order_relaxed)) {
            return Growth::None;
        }
        // The write a full map refused said why it cannot grow.
        auto [size, grown] = growth();
        if(growth_refused(env, grown - size)) {
            return Growth::Refused;
        }
        // set_mapsize demands no live transaction in this process, so
        // every snapshot dies here; the caller owns rebinding all
        // borrowers before the next suspension point.
        retire_old_snapshot();
        mdb_txn_abort(txn);
        txn = nullptr;
        if(int rc = mdb_env_set_mapsize(env, grown)) {
            LOG_FATAL("Cannot grow the index database to {}: {}",
                      format_bytes(grown),
                      mdb_strerror(rc));
        }
        map_full.store(false, std::memory_order_relaxed);
        if(int rc = mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn)) {
            LOG_FATAL("Cannot read the index database after growing it: {}", mdb_strerror(rc));
        }
        generation += 1;
        return Growth::Grown;
    }

    Copy write_compact_copy() override {
        if(!OpenLock::acquire(path, OpenLock::Kind::Exclusive, /*wait=*/false)) {
            return Copy::Busy;
        }
        // The copy holds the live pages; a volume it would fill fails every
        // other write on it until the copy fails. Off the event loop, the
        // resident snapshot is the loop's to read.
        MDB_txn* own = nullptr;
        if(int rc = mdb_txn_begin(env, nullptr, MDB_RDONLY, &own)) {
            note_error(rc);
            return Copy::Failed;
        }
        auto live = usage_of(own);
        mdb_txn_abort(own);
        auto space = fs::volume(path::parent(path));
        if(live && space) {
            auto needed = (live->pages - live->free_pages) * live->page_size;
            if(space->available < needed + needed / 4) {
                LOG_INFO("{} free beside the index database, too little for a compact copy of {}",
                         format_bytes(space->available),
                         format_bytes(needed));
                return Copy::Failed;
            }
        }
        auto copy = path + "-compact";
        if(int rc = mdb_env_copy2(env, copy.c_str(), MDB_CP_COMPACT)) {
            note_error(rc);
            LOG_WARN("Cannot write a compact copy of the index database: {}", mdb_strerror(rc));
            fs::remove(copy);
            return Copy::Failed;
        }
        // LMDB writes the copy without syncing it, while the swap renames
        // it over the file whose commits it syncs.
        auto written = fs::File::open(copy);
        if(auto error = written ? written->sync() : written.error()) {
            LOG_WARN("Cannot sync the compact copy of the index database: {}", error.message());
            fs::remove(copy);
            return Copy::Failed;
        }
        return Copy::Written;
    }

    Swap swap_compact_copy() override {
        auto copy = path + "-compact";
        auto exclusive = OpenLock::acquire(path, OpenLock::Kind::Exclusive, /*wait=*/false);
        if(!exclusive) {
            fs::remove(copy);
            return Swap::Busy;
        }
        MDB_envinfo info;
        mdb_env_info(env, &info);
        retire_old_snapshot();
        mdb_txn_abort(txn);
        txn = nullptr;
        mdb_env_close(env);
        env = nullptr;
        bool replaced = false;
        if(opened_elsewhere(path)) {
            LOG_INFO("A process of an older clice has the index database open; its file is kept");
        } else if(auto error = fs::rename(copy, path)) {
            LOG_WARN("Cannot replace the index database by its compact copy: {}", error.message());
        } else {
            replaced = true;
            auto directory = fs::Directory::open(path::parent(path));
            if(auto failed = directory ? directory->sync() : directory.error()) {
                LOG_WARN("Cannot sync the directory of the index database: {}", failed.message());
            }
        }
        if(!replaced) {
            fs::remove(copy);
        }
        if(!reopen(info.me_mapsize)) {
            return Swap::Lost;
        }
        return replaced ? Swap::Replaced : Swap::Kept;
    }

    bool corrupted() const override {
        return poisoned.load(std::memory_order_relaxed);
    }

    void condemn() override {
        condemned = true;
    }

    std::optional<PageUsage> usage() override {
        return usage_of(txn);
    }

private:
    /// How the file's pages are used as of `snapshot`.
    std::optional<PageUsage> usage_of(MDB_txn* snapshot) const {
        MDB_envinfo info;
        mdb_env_info(env, &info);
        MDB_stat tree;
        if(mdb_stat(snapshot, dbi, &tree)) {
            return std::nullopt;
        }
        PageUsage usage{
            .page_size = tree.ms_psize,
            .pages = info.me_last_pgno + 1,
            .tree_pages = tree.ms_branch_pages + tree.ms_leaf_pages,
            .overflow_pages = tree.ms_overflow_pages,
        };
        // LMDB keeps its free list in database 0, one record per write
        // transaction that freed pages: their count, then their numbers.
        MDB_cursor* cursor = nullptr;
        if(mdb_cursor_open(snapshot, 0, &cursor)) {
            return std::nullopt;
        }
        MDB_val key;
        MDB_val value;
        while(mdb_cursor_get(cursor, &key, &value, MDB_NEXT) == 0) {
            std::size_t count = 0;
            std::memcpy(&count, value.mv_data, sizeof(count));
            usage.free_pages += count;
        }
        mdb_cursor_close(cursor);
        return usage;
    }

    /// Open the environment again after swap_compact_copy() closed it; false,
    /// the handle unusable, when that fails (logged).
    bool reopen(std::size_t mapsize) {
        make_sparse(path);
        int rc = mdb_env_create(&env);
        if(rc == 0) {
            configure(env, mapsize);
            rc = mdb_env_open(env, path.c_str(), lmdb_flags, 0644);
        }
        if(rc == 0) {
            rc = mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn);
        }
        if(rc == 0) {
            rc = mdb_dbi_open(txn, nullptr, 0, &dbi);
        }
        if(rc != 0) {
            LOG_ERROR("Cannot open the index database at {} again: {}", path, mdb_strerror(rc));
            mdb_txn_abort(txn);
            txn = nullptr;
            mdb_env_close(env);
            env = nullptr;
            return false;
        }
        generation += 1;
        return true;
    }

    /// A value of the read snapshot as a ReadBlob. LMDB keeps bytes
    /// readable_in_place only for overflow-page values; a small inline
    /// value is copied and the copy is immortal (generation 0).
    ReadBlob blob_of(const MDB_val& value) const {
        llvm::StringRef bytes(static_cast<const char*>(value.mv_data), value.mv_size);
        if(!readable_in_place(bytes)) {
            return {.buffer = llvm::MemoryBuffer::getMemBufferCopy(bytes)};
        }
        return {.buffer = llvm::MemoryBuffer::getMemBuffer(bytes,
                                                           "",
                                                           /*RequiresNullTerminator=*/false),
                .generation = generation};
    }

    /// Visit the records of `kind` in key order, keys without their prefix,
    /// until `fn` returns false.
    void scan(BlobKind kind,
              llvm::function_ref<bool(llvm::StringRef key, const MDB_val& value)> fn) {
        MDB_cursor* cursor = nullptr;
        if(int rc = mdb_cursor_open(txn, dbi, &cursor)) {
            note_error(rc);
            return;
        }
        char prefix = kind_prefix(kind);
        MDB_val key{1, &prefix};
        MDB_val value;
        int rc = mdb_cursor_get(cursor, &key, &value, MDB_SET_RANGE);
        llvm::StringRef previous(&prefix, 1);
        while(rc == 0) {
            llvm::StringRef bytes(static_cast<const char*>(key.mv_data), key.mv_size);
            // LMDB checks a page's type on a lookup but only asserts it on a
            // cursor walk, which then reads a damaged page as keys out of
            // order (a zeroed one as an empty key).
            if(bytes <= previous) {
                mark_corrupt(std::format("a page among the records under '{}' is damaged", prefix));
                break;
            }
            if(bytes[0] != prefix || !fn(bytes.drop_front(), value)) {
                break;
            }
            previous = bytes;
            rc = mdb_cursor_get(cursor, &key, &value, MDB_NEXT);
        }
        if(rc != 0 && rc != MDB_NOTFOUND) {
            note_error(rc);
        }
        mdb_cursor_close(cursor);
    }

    /// The map's size and the size a full map grows to.
    std::pair<std::size_t, std::size_t> growth() const {
        MDB_envinfo info;
        mdb_env_info(env, &info);
        return {info.me_mapsize, std::max<std::size_t>(info.me_mapsize * 2, lmdb_small_mapsize)};
    }

    /// Latch corruption-family read errors for the loader's rebuild
    /// decision; everything else stays "missing or transiently unreadable".
    void note_error(int rc) {
        if(is_corruption(rc)) {
            mark_corrupt(mdb_strerror(rc));
        }
    }

    /// Latch corruption, logging where it was first met.
    void mark_corrupt(llvm::StringRef what) {
        if(!poisoned.exchange(true, std::memory_order_relaxed)) {
            LOG_ERROR("The index database at {} is damaged: {}", path, what);
        }
    }

private:
    MDB_env* env;

    MDB_dbi dbi;

    /// Current read snapshot; owned by the opening (event-loop) thread.
    MDB_txn* txn;

    /// Pre-advance snapshots kept alive while their borrowers migrate; a
    /// migration cancelled mid-way leaves entries for the next one.
    llvm::SmallVector<MDB_txn*, 2> outstanding;

    std::uint64_t generation = 1;

    std::string path;

    /// Set by write() on the pool thread, consumed by grow() on the loop.
    std::atomic<bool> map_full = false;

    /// See note_error()/corrupted(); written on both loop and pool threads.
    std::atomic<bool> poisoned = false;

    bool condemned = false;

    /// A reader's lock on the `-open` file, held as long as the database
    /// is open; the writer holds none.
    std::optional<OpenLock> open_lock;
};

enum class MetaCheck : std::uint8_t {
    Ok,
    /// Another clice's layout: a foreign schema, word size or byte order,
    /// or records without any meta (delete and rebuild when writable).
    Foreign,
    /// Could not validate right now; touch nothing.
    Transient,
};

/// The corruption a read of the database met: LMDB's return code.
struct Corruption {
    int rc = 0;
};

/// Validates the meta record under the resident transaction; initializes
/// it first on a fresh (provably empty) writable database.
std::expected<MetaCheck, Corruption>
    check_meta(MDB_env* env, MDB_dbi dbi, MDB_txn* txn, bool read_only) {
    auto mk = to_val(meta_key);
    MDB_val value;
    int rc = mdb_get(txn, dbi, &mk, &value);
    MetaRecord expected;
    if(rc == 0) {
        bool ok = value.mv_size == sizeof(MetaRecord) &&
                  std::memcmp(value.mv_data, &expected, sizeof(MetaRecord)) == 0;
        return ok ? MetaCheck::Ok : MetaCheck::Foreign;
    }
    if(rc != MDB_NOTFOUND) {
        if(is_corruption(rc)) {
            return std::unexpected(Corruption{rc});
        }
        return MetaCheck::Transient;
    }
    // Meta missing: only a provably EMPTY database may be initialized in
    // place — populated bytes without our meta are a foreign layout, and
    // writing our meta into them would bypass the schema gate.
    MDB_stat stat;
    if(mdb_stat(txn, dbi, &stat) != 0) {
        return MetaCheck::Transient;
    }
    if(stat.ms_entries != 0) {
        return MetaCheck::Foreign;
    }
    if(read_only) {
        return MetaCheck::Ok;
    }
    MDB_txn* wtxn = nullptr;
    if(mdb_txn_begin(env, nullptr, 0, &wtxn) != 0) {
        return MetaCheck::Transient;
    }
    MDB_val mv{sizeof(MetaRecord), &expected};
    if(mdb_put(wtxn, dbi, &mk, &mv, 0) != 0) {
        mdb_txn_abort(wtxn);
        return MetaCheck::Transient;
    }
    return mdb_txn_commit(wtxn) == 0 ? MetaCheck::Ok : MetaCheck::Transient;
}

std::expected<std::unique_ptr<LmdbDatabase>, std::string> open_lmdb_env(llvm::StringRef directory,
                                                                        std::size_t initial_mapsize,
                                                                        bool read_only) {
    auto path = path::join(directory, lmdb_file_name);

    // LMDB takes an empty file for a new database and writes its first
    // pages, which a read-only open cannot.
    if(read_only) {
        if(auto status = fs::status(path); status && status->size == 0) {
            return std::unexpected(
                std::format("Index database at {} is empty; run `clice index` to build it", path));
        }
    }

    auto mapsize = initial_mapsize != 0 ? initial_mapsize : default_mapsize();

    // A writer killed while writing a compact copy left it behind; only a
    // writer writes one.
    if(!read_only) {
        fs::remove(path + "-compact");
    }

    // The writer swaps in a compact copy while no reader has the file open,
    // for milliseconds, which a reader arriving meanwhile waits out. The
    // writer itself only makes sure the lock file exists for readers that
    // may not create it.
    std::optional<OpenLock> open_lock;
    if(read_only) {
        open_lock = OpenLock::acquire(path, OpenLock::Kind::Shared, /*wait=*/true);
        if(!open_lock) {
            return std::unexpected(std::format("Cannot lock {}-open for reading", path));
        }
    } else {
        fs::File::open(path + "-open", {.write = true, .create = true});
        if(!fs::exists(path + "-lock")) {
            if(auto error = check_room_for_lock(path)) {
                return std::unexpected(
                    std::format("No room for the index database at {}: {}", path, error.message()));
            }
        }
    }

    // One recovery retry: confirmed corruption (or a meta mismatch) is
    // repaired by deleting the database — it is a rebuildable cache, and
    // the writer lock guarantees no other live process is using it.
    // Transient errors (permissions, fd/memory pressure) must NOT delete
    // anything: persistence is disabled for this session instead, the
    // same discipline the loader applies to an unreadable header.
    bool repaired = false;
    int reopens = 0;
    // Why the last attempt gave up.
    std::string why;
    while(true) {
        // Giving up must not leave behind a file this attempt created
        // (make_sparse and mdb_env_open both create on demand): a later
        // session would misread the abandoned uninitialized placeholder as
        // corruption and log a spurious rebuild.
        bool created = !read_only && !fs::exists(path);
        auto discard_created = [&] {
            if(created) {
                remove_database_files(path);
            }
        };
        if(!read_only) {
            make_sparse(path);
        }
        MDB_env* env = nullptr;
        if(int rc = mdb_env_create(&env)) {
            discard_created();
            return std::unexpected(
                std::format("Cannot create the index database environment: {}", mdb_strerror(rc)));
        }
        configure(env, mapsize);
        // LIMITATION: a reader takes LMDB's own lock too, so a database
        // whose lock file it may not write — another user's index — opens
        // for no `clice query`; one on a read-only mount does, where LMDB
        // skips the lock.
        unsigned flags = lmdb_flags | (read_only ? MDB_RDONLY : 0);
        // True = the failure was repaired by deleting the database and the
        // loop should retry; false = give up with persistence disabled.
        auto fail = [&](int rc, llvm::StringRef stage) {
            mdb_env_close(env);
            if(read_only && is_corruption(rc)) {
                why = std::format(
                    "Index database at {} is damaged ({} failed: {}); run `clice index` to "
                    "repair it",
                    path,
                    stage,
                    mdb_strerror(rc));
                return false;
            }
            if(is_corruption(rc) && !repaired) {
                LOG_WARN("Index database at {} is corrupt ({} failed: {}); rebuilding",
                         path,
                         stage,
                         mdb_strerror(rc));
                remove_database_files(path);
                repaired = true;
                return true;
            }
            why = std::format("Cannot open the index database at {} ({} failed: {})",
                              path,
                              stage,
                              mdb_strerror(rc));
            discard_created();
            return false;
        };

        if(int rc = mdb_env_open(env, path.c_str(), flags, 0644)) {
            if(fail(rc, "open")) {
                continue;
            }
            return std::unexpected(std::move(why));
        }
        if(!read_only) {
            clear_dead_readers(env);
        }
        MDB_txn* txn = nullptr;
        int rc = mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn);
        if(rc == MDB_MAP_RESIZED) {
            // Another process grew the map between open and here; adopt
            // its size (no transaction is active yet) and retry once.
            mdb_env_set_mapsize(env, 0);
            rc = mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn);
        }
        // The last process to close finds itself alone and destroys the
        // lock file's mutexes, racing an opener blocked on its shared lock
        // meanwhile: that opener's first transaction fails with EINVAL. A
        // reopen finds the lock file unowned and initializes it afresh.
        if(rc == EINVAL && reopens < 3) {
            mdb_env_close(env);
            reopens += 1;
            // No event: the closing process is done with the lock file
            // unannounced; each reopen gives it a little longer.
            this_thread::sleep_for(chrono::milliseconds(10 * reopens));
            continue;
        }
        if(rc != 0) {
            if(fail(rc, "snapshot")) {
                continue;
            }
            return std::unexpected(std::move(why));
        }
        if(read_only) {
            if(auto [length, declared] = coverage(env); length < declared) {
                mdb_txn_abort(txn);
                mdb_env_close(env);
                return std::unexpected(
                    std::format("Index database at {} is shorter than its pages ({} of {}); run "
                                "`clice index` to repair it",
                                path,
                                format_bytes(length),
                                format_bytes(declared)));
            }
        } else if(int cover_rc = cover_declared_pages(env)) {
            mdb_txn_abort(txn);
            if(fail(cover_rc, "cover")) {
                continue;
            }
            return std::unexpected(std::move(why));
        }
        MDB_dbi dbi;
        if(int dbi_rc = mdb_dbi_open(txn, nullptr, 0, &dbi)) {
            mdb_txn_abort(txn);
            if(fail(dbi_rc, "dbi")) {
                continue;
            }
            return std::unexpected(std::move(why));
        }
        auto meta = check_meta(env, dbi, txn, read_only);
        if(!meta) {
            mdb_txn_abort(txn);
            if(fail(meta.error().rc, "meta")) {
                continue;
            }
            return std::unexpected(std::move(why));
        }
        switch(*meta) {
            case MetaCheck::Ok: break;
            case MetaCheck::Foreign: {
                mdb_txn_abort(txn);
                mdb_env_close(env);
                if(read_only) {
                    return std::unexpected(std::format(
                        "Index database at {} was written by another version of clice; run "
                        "`clice index` to rebuild it",
                        path));
                }
                if(repaired) {
                    return std::unexpected(std::format(
                        "Cannot replace the index database at {}, which another version of clice "
                        "wrote",
                        path));
                }
                LOG_INFO("Index database at {} was written by another version of clice; rebuilding",
                         path);
                remove_database_files(path);
                repaired = true;
                continue;
            }
            case MetaCheck::Transient: {
                mdb_txn_abort(txn);
                mdb_env_close(env);
                discard_created();
                return std::unexpected(
                    std::format("Cannot validate the index database at {}", path));
            }
        }
        return std::make_unique<LmdbDatabase>(env, dbi, txn, std::move(path), std::move(open_lock));
    }
}

enum class FsLocality : std::uint8_t {
    Local,
    Remote,
    /// FUSE fronts anything from a local overlay to sshfs; LMDB may or
    /// may not survive there — warn and respect the configuration.
    Unknown,
};

FsLocality filesystem_locality(llvm::StringRef dir) {
    auto volume = fs::volume(dir);
    if(!volume) {
        // Undetermined counts as local: an over-eager fallback would
        // silently fork the index lineage.
        LOG_WARN("Cannot determine whether {} is a local filesystem ({}); assuming local",
                 dir,
                 volume.error().message());
        return FsLocality::Local;
    }
    if(volume->remote) {
        return FsLocality::Remote;
    }
    return volume->type == "fuse" ? FsLocality::Unknown : FsLocality::Local;
}

}  // namespace

std::string database_directory(const CacheStore& store, const DatabaseKey& key) {
    if(key.configuration.empty() && key.resolved.empty()) {
        return path::join(store.base_dir(), "index", "default");
    }
    constexpr std::size_t label_size = 32;
    std::string label = key.configuration;
    if(!key.resolved.empty()) {
        llvm::StringRef resolved = key.resolved;
        llvm::StringRef directory = path::parent(resolved.drop_front(resolved.rfind('\n') + 1));
        if(!label.empty()) {
            label += '-';
        }
        auto tail = directory.take_back(label_size - std::min(label.size(), label_size));
        // Whole directory names only.
        auto separator = [](char c) {
            return path::is_separator(c);
        };
        if(tail.size() < directory.size()) {
            tail = tail.drop_until(separator);
        }
        tail = tail.drop_while(separator);
        label += tail;
    }
    auto name = llvm::StringRef(label).take_front(label_size).lower();
    for(char& c: name) {
        if(!llvm::isAlnum(c) && c != '-' && c != '_') {
            c = '_';
        }
    }
    name += std::format("~{:016x}", llvm::xxh3_64bits(key.str()));
    return path::join(store.base_dir(), "index", name);
}

bool database_exists(const CacheStore& store, const DatabaseKey& key) {
    return fs::exists(path::join(database_directory(store, key), lmdb_file_name));
}

std::expected<std::unique_ptr<BlobDatabase>, std::string>
    open_lmdb_database(CacheStore& store,
                       const DatabaseKey& key,
                       std::size_t initial_mapsize,
                       bool read_only) {
    read_only = read_only || store.read_only();
    auto directory = database_directory(store, key);
    if(read_only) {
        if(!database_exists(store, key)) {
            return std::unexpected(std::format("No index database at {}", directory));
        }
    } else if(auto made = fs::create_directories(directory); !made) {
        return std::unexpected(std::format("Cannot create the index database directory {}: {}",
                                           directory,
                                           made.error().message()));
    }
    auto db = open_lmdb_env(directory, initial_mapsize, read_only);
    if(!db) {
        return std::unexpected(std::move(db.error()));
    }
    LOG_INFO("Index database: {}", directory);
    return std::move(*db);
}

std::expected<std::unique_ptr<BlobDatabase>, std::string> open_database(CacheStore& store,
                                                                        const DatabaseKey& key,
                                                                        bool read_only) {
    // FIXME: no index database on remote filesystems (NFS, SMB, WSL drvfs):
    // their locking and cache coherence differ too much to trust LMDB or one
    // untested fallback there, so a cache directory there serves no project.
    switch(filesystem_locality(store.base_dir())) {
        case FsLocality::Local: break;
        case FsLocality::Remote: {
            return std::unexpected(std::format(
                "The index in {} is on a remote filesystem, which its database does not support "
                "(set `cache_dir` in clice.toml to a directory on a local disk)",
                store.base_dir()));
        }
        case FsLocality::Unknown: {
            LOG_WARN(
                "{} is on a FUSE filesystem; the index database needs "
                "local-filesystem semantics and may misbehave there",
                store.base_dir());
            break;
        }
    }
    return open_lmdb_database(store, key, 0, read_only);
}

}  // namespace clice::index
