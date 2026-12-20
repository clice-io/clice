module clice:unittests.utils.indexer_fixture;

import :command.table;
import :compile.compilation;
import :index.database;
import :index.indexing;
import :index.project_index;
import :index.project_index.manifest;
import :index.indexing.tu_index;
import :project.background;
import :project.project;
import :settings.rules;
import :support.prelude;
import :support.signal;
import :support.text;
import :unittests.utils.cdb_helper;
import :unittests.utils.project_fixture;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.cache_store;
import :vfs.file_table;
import :vfs.ids;
import :vfs.path;
import :worker.pool;

namespace clice::testing {

/// Test fixture with friend access to the reindex queue's internals. The
/// take wrappers (merge/save/load/drop_index) route each index report back
/// into the background index, as the production callers do.
struct IndexerFixture {
    using Decision = ReindexQueue::FailureDecision;

    constexpr static unsigned budget = BackgroundIndex::max_requeues;

    /// Where the project's cache store lives: a project that builds has
    /// one. A test reopening a store across fixtures opens its own
    /// (open_store).
    TempDir cache;

    async::event_loop loop;
    FileTable files;
    WorkerPool pool{loop};
    Project project{files, {}, &loop, &pool};
    BackgroundIndex& background = project.background_index;
    ReindexQueue& queue = project.background_index.reindexes;

    /// The files of every index change the project told of, in order.
    llvm::SmallVector<Fid> changed;

    Signal<llvm::ArrayRef<Fid>>::Connection changed_conn = project.on_index_changed.connect(
        [this](llvm::ArrayRef<Fid> files) { changed.append(files.begin(), files.end()); });

    IndexerFixture() {
        project.rules = Rules(project.settings, project.root, "");
        open_cache(cache, project);
    }

    struct Unit {
        std::string name;
        std::vector<std::string> extra_args;
    };

    /// List `units` — files of `tmp`, each with the extra arguments it is
    /// indexed with — in the project's compilation database, as the build
    /// lists the units a test indexes: a load keeps a unit's index only
    /// while the build compiles it.
    void list_units(TempDir& tmp, llvm::ArrayRef<Unit> units) {
        std::vector<CDBEntry> entries;
        for(auto& unit: units) {
            entries.push_back({tmp.root, tmp.path(unit.name), unit.extra_args});
        }
        write_cdb(tmp, project.cdb, build_cdb_json(entries));
    }

    /// Merge a worker result under the command the build gives its unit and
    /// take its report, as the unit run does.
    bool merge(llvm::StringRef data) {
        std::uint64_t command = 0;
        if(auto view = index::TUIndex::from_bytes(data); view.loaded()) {
            auto unit = files.intern(Spelling::absolute(view.path(view.focus_file())));
            command = project.command_identity(unit);
        }
        auto report = project.index.merge(data, {}, command);
        if(report) {
            project.take_report(*report);
        }
        return report.has_value();
    }

    /// One save, its report taken back —
    /// without Project::save's retry, so a test observes each save.
    async::task<> async_save(index::SearchRebuild search = index::SearchRebuild::Behind) {
        project.take_report(co_await project.write_database(search));
    }

    /// Load and take the report, as the project's opening does, reconciled
    /// with the build on a writable database. Returns the decode result
    /// (false = a header of another format, or corrupt).
    bool load() {
        if(project.database) {
            project.saved_members.read(*project.database);
        }
        index::IndexReport report;
        bool decoded =
            project.load_saved(project.database && !project.database->read_only(), report);
        project.take_report(report);
        return decoded;
    }

    void drop_index(Fid id) {
        index::IndexReport report;
        project.index.drop(id, report);
        project.take_report(report);
    }

    /// Replace the database with a fresh one, as corruption recovery does.
    void reopen_database() {
        project.reopen_fresh_database();
    }

    /// Record a terminally failed attempt, as the index task's failure
    /// decisions do.
    void mark_failed(Fid id) {
        background.record(id, {.failed = true});
    }

    /// How many files' latest attempts failed for good.
    std::size_t failures() const {
        return ranges::count_if(background.last_attempts(),
                                [](const auto& entry) { return entry.second.failed; });
    }

    /// Take the next pending reindex from the queue as a pass would.
    std::optional<ReindexQueue::TakenReindex> take() {
        queue.begin_pass([](Fid) { return false; });
        auto taken = queue.take_next();
        queue.end_pass();
        return taken;
    }

    /// Fail an actual taken dispatch.
    ReindexQueue::FailureResult fail(const ReindexQueue::TakenReindex& taken,
                                     ReindexQueue::Failure failure) {
        return queue.on_dispatch_failure(taken, failure);
    }

    /// Pending work of `id`, if any (friend inspection for tests).
    static std::optional<ReindexQueue::Work> pending_work(const ReindexQueue& queue, Fid id) {
        auto it = queue.entries.find(id);
        return it != queue.entries.end() ? it->second.pending : std::nullopt;
    }

    /// Pending kind of `id`, if any (friend inspection for tests).
    static std::optional<ReindexKind> pending_kind(const ReindexQueue& queue, Fid id) {
        if(auto work = pending_work(queue, id)) {
            return work->kind;
        }
        return std::nullopt;
    }

    std::optional<ReindexKind> pending_kind(Fid id) const {
        return pending_kind(queue, id);
    }

    /// Every file `queue` holds a live entry for (pending or in flight), sorted.
    static llvm::SmallVector<Fid> pending_files(const ReindexQueue& queue) {
        auto files = llvm::to_vector(llvm::make_first_range(queue.entries));
        ranges::sort(files);
        return files;
    }

    std::uint64_t seq(Fid id) {
        return queue.latest_seq(id).value_or(std::numeric_limits<std::uint64_t>::max());
    }

    std::uint64_t content_seq(Fid id) {
        auto it = queue.entries.find(id);
        return it == queue.entries.end() ? 0u : it->second.content_seq;
    }

    unsigned requeues(Fid id) {
        auto it = queue.entries.find(id);
        return it == queue.entries.end() ? 0u : it->second.requeues;
    }

    void set_requeues(Fid id, unsigned n) {
        queue.entries.find(id)->second.requeues = n;
    }

    /// Wake waiters parked on `id` up through `seq` (called on the running loop).
    void wake_waiters(Fid id, std::uint64_t seq) {
        background.wake_waiters(id, seq);
    }

    /// Clear the staleness cache: per-pass FileVersion results are
    /// cleared by BackgroundIndex::run_pass, which these tests bypass.
    void clear_staleness_cache() {
        project.index.clear_staleness_cache();
    }

    /// The instantiation keys the worker indexing `tu` may skip, as the
    /// unit run asks for them.
    std::vector<std::uint64_t> known_instantiations(Fid tu) {
        return project.index.known_instantiations(tu, project.dep_graph.include_closure(tu));
    }

    /// Judge staleness inside the current pass (see clear_staleness_cache).
    bool needs_reindex(llvm::StringRef path) {
        return project.index.needs_reindex(project.file_table.intern(Spelling::absolute(path)));
    }

    /// Run one save() to completion on the fixture's loop.
    void save(index::SearchRebuild search = index::SearchRebuild::Behind) {
        auto task = async_save(search);
        loop.schedule(task);
        loop.run();
    }
};

/// The pending kind of `file` in `project`'s background queue, if queued.
inline std::optional<ReindexKind> pending_kind(const Project& project, Fid file) {
    return IndexerFixture::pending_kind(project.background_index.queue(), file);
}

/// The files the background index of `project` owes a reindex of `kind`,
/// sorted.
inline llvm::SmallVector<Fid> queued(Project& project, ReindexKind kind) {
    auto& queue = project.background_index.queue();
    return ranges::to<llvm::SmallVector<Fid>>(
        views::filter(IndexerFixture::pending_files(queue),
                      [&](Fid file) { return IndexerFixture::pending_kind(queue, file) == kind; }));
}

/// Give the unit an index of its own.
inline void index_unit(Project& project, Fid tu) {
    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = project.file_table.intern_version(tu, 1);
    project.index.apply_manifest(tu, std::move(manifest));
}

/// The TUs that contributed to `file`, each with its variant.
inline llvm::SmallDenseMap<Fid, std::uint64_t, 2> contributions_of(const index::ProjectIndex& index,
                                                                   Fid file) {
    llvm::SmallDenseMap<Fid, std::uint64_t, 2> contributions;
    index.for_each_contribution(file, [&](Fid tu, std::uint64_t variant) {
        contributions[tu] = variant;
    });
    return contributions;
}

struct IndexedTU {
    /// TU index bytes, as a worker would ship them.
    std::string data;

    /// The TU's canonical path inside the index.
    std::string tu_path;
};

/// Index a real on-disk file in-process into its TU index bytes, the
/// sections of `known` variants left empty and the `known_instantiations`
/// not walked.
inline IndexedTU index_file(TempDir& tmp,
                            llvm::StringRef file,
                            std::vector<std::string> extra_args = {},
                            llvm::ArrayRef<std::uint64_t> known = {},
                            llvm::ArrayRef<std::uint64_t> known_instantiations = {}) {
    std::string resource = std::string(resource_dir());
    std::vector<std::string> args =
        {"clang++", "-fsyntax-only", "-resource-dir", resource, "-c", std::string(file)};
    args.insert(args.end(), extra_args.begin(), extra_args.end());

    CompilationParams cp;
    cp.kind = CompilationKind::Whole;
    cp.input.directory = std::string(tmp.root);
    cp.input.arguments = std::move(args);

    auto unit = compile(std::move(cp));
    if(!unit->completed()) {
        return {};
    }
    IndexedTU result;
    result.data = std::string(as_chars(index::build_tu_index(
        *unit,
        {.known_variants = known, .known_instantiations = known_instantiations})));
    auto view = index::TUIndex::from_bytes(result.data);
    if(!view.loaded()) {
        return {};
    }
    result.tu_path = std::string(view.path(view.focus_file()));
    return result;
}

/// open_cache, and the project's database in the store.
inline void open_store(TempDir& tmp, Project& project) {
    open_cache(tmp, project);
    project.database = index::open_lmdb_database(*project.store, {}).value_or(nullptr);
}

/// Plant a blob between sessions (no fixture may be alive — the writer
/// lock), as the residue of a crash or a foreign writer.
inline void
    inject_blob(TempDir& tmp, index::BlobKind kind, llvm::StringRef key, llvm::StringRef bytes) {
    auto store = CacheStore::open(tmp.path("cache"), 1);
    ZASSERT(store);
    auto db = index::open_lmdb_database(*store, {}).value_or(nullptr);
    ZASSERT(db != nullptr);
    index::BlobDatabase::Blob blob{kind, key.str(), copy_bytes(bytes)};
    ZASSERT(db->write(blob, {}));
}

}  // namespace clice::testing
