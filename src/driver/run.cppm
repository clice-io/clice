module clice:driver.run;

import :driver.driver;
import :feature.query;
import :index.query;
import :index.database.writer_lock;
import :project.discovery;
import :project.background;
import :project.project;
import :server.control;
import :settings.settings;
import :support.logging;
import :support.prelude;
import :support.process;
import :support.text;
import :support.version;
import :vfs.file_table;
import :vfs.path;
import :worker.pool;
import :worker.protocol;

namespace clice::driver {

/// The root `where` names, found from `start`, and its configuration
/// (load_settings, `options` beside the configuration asked for and the
/// user's file): its warnings logged, its errors the run's, each where it
/// is, as compilers name a place.
inline std::expected<std::pair<Spelling, LoadedSettings>, ProjectError>
    read_project(const ProjectOptions& where,
                 LoadSettingsOptions options = {},
                 const Spelling& start = Spelling::cwd()) {
    auto root = where.root(start);
    if(!root) {
        return std::unexpected(ProjectError{.message = std::move(root.error())});
    }
    options.configuration = where.build.configuration;
    CanonicalPath canonical(*root);
    logging::set_project_roots({canonical.str()});
    auto shown = root->str();
    options.root_name = shown;
    auto user_file = user_settings_file();
    options.user_file = user_file;
    auto loaded = load_settings(canonical, options);
    std::vector<std::string> errors;
    for(auto& issue: loaded.issues) {
        auto text = location(issue.file, issue.line, issue.column) + issue.message;
        if(issue.severity == SettingsIssue::Severity::Warning) {
            LOG_WARN("{}", text);
        } else {
            errors.push_back(std::move(text));
        }
    }
    if(!errors.empty()) {
        return std::unexpected(ProjectError{.message = llvm::join(errors, "\n")});
    }
    return std::pair{std::move(*root), std::move(loaded)};
}

/// A project opened for a subcommand reading it: the project over a file
/// table of its own, which names files as the command line does.
struct OpenedProject {
    explicit OpenedProject(const Spelling& root) : project(files, CanonicalPath(root)) {
        files.spell_root(root);
    }

    FileTable files;

    Project project;

    /// What its opening found.
    Project::Opened opened;

    /// The units a --fresh refresh could not index, whose shards are as
    /// absent as a withheld file's.
    std::vector<std::string> failed;
};

/// The project at `root` under `loaded`, opened for a subcommand reading it
/// as `options` say, `configuration` set from `loaded`. `check_disk`: the
/// reads of its index withhold a file whose content moved on since it was
/// indexed, each file checked on disk once; off, they serve every file as it
/// was indexed.
inline std::unique_ptr<OpenedProject> open_at(const Spelling& root,
                                              LoadedSettings loaded,
                                              Project::OpenOptions options,
                                              bool check_disk = true) {
    auto opened = std::make_unique<OpenedProject>(root);
    auto& project = opened->project;
    project.settings = std::move(loaded.settings);
    options.configuration = loaded.configuration;
    options.freshness = check_disk ? index::FreshnessOptions{.check_disk = true}
                                   : index::FreshnessOptions{.withhold = false};
    opened->opened = project.open(options);
    return opened;
}

/// The project at `root` under `loaded` with its index, read-only, and
/// `load` of its build; the error says why the index cannot be read.
inline std::expected<std::unique_ptr<OpenedProject>, ProjectError>
    open_index(const Spelling& root,
               LoadedSettings loaded,
               Project::OpenOptions::Load load,
               bool check_disk = true) {
    auto opened = open_at(root,
                          std::move(loaded),
                          {
                              .load = load,
                              .cache = Project::OpenOptions::Cache::Read,
                          },
                          check_disk);
    if(!opened->opened.unreadable.empty()) {
        return std::unexpected(ProjectError{.message = std::move(opened->opened.unreadable)});
    }
    return opened;
}

/// What the answers about symbols and files read of `project` (feature::query).
inline feature::query::Context query_context(const Project& project) {
    return {
        .query = project.index_query,
        .root = project.root,
        .cwd = Spelling::cwd(),
        .documentation = project.settings.documentation,
    };
}

/// The files an answer lists as stale, by why its entries of them are
/// missing: changed since the last index (the query withheld them),
/// asked about but never indexed, or failed to index under --fresh.
struct StaleFiles {
    std::vector<std::string> changed;

    std::vector<std::string> unindexed;

    std::vector<std::string> failed;

    /// All of them, sorted, once each: the answer's `stale`.
    std::vector<std::string> all() const {
        std::vector<std::string> listed;
        listed.append_range(changed);
        listed.append_range(unindexed);
        listed.append_range(failed);
        ranges::sort(listed);
        listed.erase(ranges::unique(listed).begin(), listed.end());
        return listed;
    }

    /// What an error ends with when it may stem from them, so a symbol
    /// missing from one of them does not read as missing from the project;
    /// empty when there are none.
    std::string note() const {
        llvm::SmallVector<std::string, 3> reasons;
        if(!changed.empty()) {
            reasons.push_back(
                std::format("{} left out, changed since the last index: rerun with --fresh",
                            counted(changed.size(), "file", "files")));
        }
        if(!unindexed.empty()) {
            reasons.push_back(std::format("{} not in the index: run `clice index`",
                                          counted(unindexed.size(), "file", "files")));
        }
        if(!failed.empty()) {
            reasons.push_back(
                std::format("{} failed to index", counted(failed.size(), "unit", "units")));
        }
        return llvm::join(reasons, "; ");
    }
};

/// The stale files of an answer about `project`: those it withheld, with
/// `changed` (files a rename found not current), `unindexed` and `failed`.
inline StaleFiles stale_files(const Project& project,
                              std::vector<std::string> changed,
                              std::vector<std::string> unindexed,
                              std::vector<std::string> failed) {
    for(auto file: project.freshness.withheld()) {
        changed.emplace_back(project.file_table.display(file));
    }
    StaleFiles stale{std::move(changed), std::move(unindexed), std::move(failed)};
    for(auto* list: {&stale.changed, &stale.unindexed, &stale.failed}) {
        ranges::sort(*list);
        list->erase(ranges::unique(*list).begin(), list->end());
    }
    return stale;
}

/// A snapshot of a batch index run's progress within the current pass:
/// units finished (indexed, skipped as fresh, or failed) against the
/// pass's total, and the files failed for good so far.
struct BatchProgress {
    std::size_t completed = 0;
    std::size_t total = 0;
    std::size_t failed = 0;

    /// A unit compiling for long, and for how many seconds.
    struct Slow {
        std::string unit;

        std::int64_t seconds = 0;
    };

    /// The units compiling for more than `slow_after`, longest first.
    std::vector<Slow> slow;

    constexpr static auto slow_after = chrono::seconds(30);

    /// The slow units for a progress line to end with: `; compiling 41s:
    /// a.cpp, 35s: b.cpp`; empty when there are none.
    std::string slow_units() const {
        if(slow.empty()) {
            return {};
        }
        constexpr std::size_t shown = 3;
        llvm::SmallVector<std::string, shown> listed;
        for(auto& unit: views::take(slow, shown)) {
            listed.push_back(std::format("{}s: {}", unit.seconds, unit.unit));
        }
        auto more =
            slow.size() > shown ? std::format(" and {} more", slow.size() - shown) : std::string();
        return std::format("; compiling {}{}", llvm::join(listed, ", "), more);
    }
};

/// The project a batch run works on, as the command read it.
struct BatchProject {
    /// The project's root as the command line spells it; the result names
    /// files under this spelling.
    Spelling root;

    /// Its settings (load_settings), without errors.
    LoadedSettings loaded;

    /// Stateless worker count override; 0 runs one per logical core for
    /// indexing, the configuration's count for linting.
    std::uint32_t workers = 0;
};

struct BatchOptions {
    BatchProject project;

    /// Called on the event loop when a pass begins or ends and every ten
    /// seconds in between; null for no progress reporting.
    llvm::function_ref<void(const BatchProgress&)> on_progress;
};

/// What a batch indexing run did, for the driver's report. The run's own
/// story goes to the log; this carries only what the CLI prints and the
/// exit code encodes.
struct BatchResult {
    int exit_code = 0;

    /// A signal interrupted the run; the saved progress (all of it unless
    /// `unsaved`) lets a rerun resume.
    bool interrupted = false;

    /// The run reached its final summary (early failures skip it).
    bool completed = false;

    /// Why the run stopped before indexing: the workers did not start, no
    /// database could take the index, or there was nothing to index.
    protocol::optional<std::string> error;

    std::size_t indexed_tus = 0;

    std::size_t shard_count = 0;
    std::uint64_t shard_bytes = 0;
    std::size_t symbol_count = 0;

    /// Paths of the units that failed for good, sorted.
    std::vector<std::string> failed;

    /// A unit whose worker ran out of memory with no other work beside it,
    /// at `memory` bytes: it does not fit this machine.
    struct TooBig {
        std::string unit;

        std::uint64_t memory = 0;
    };

    /// The units too big for this machine, sorted by path.
    std::vector<TooBig> too_big;

    /// A unit indexed although its compile reported errors.
    struct UnitErrors {
        std::string unit;
        std::vector<worker::LocatedMessage> errors;
    };

    /// The units indexed although their compile reported errors, sorted
    /// by path: their index holds what parsed.
    std::vector<UnitErrors> compiled_with_errors;

    /// The session log directory; empty when file logging is off.
    std::string session_dir;

    /// Index state remained that the final save could not commit; a rerun
    /// cannot resume from it.
    bool unsaved = false;

    /// Why the database refused the last save, when it did (Project::save_error).
    protocol::optional<std::string> save_error;

    /// The index database was damaged: the final save discarded it, and
    /// the next run rebuilds the index.
    bool damaged = false;

    double seconds = 0;
};

/// One-shot batch indexing on the project's own builds — no sessions, no
/// transports: open the project, drain the background index, persist, and
/// wind down in the order of contract 2. Runs its own event loop to completion.
/// Passes start immediately and indexing happens even when the settings
/// keep the background index disabled — running the command is the
/// request itself.
BatchResult run_batch_index(const BatchOptions& options);

/// What a batch run of `clice index` or `clice lint` works on: the
/// process's own file table and worker pool, and the project building over
/// them.
struct BatchRun {
    async::event_loop& loop;

    FileTable files;

    WorkerPool pool{loop};

    Project project{files, {}, &loop, &pool};

    /// The session log directory start_batch created; empty when file
    /// logging is off.
    std::string session_dir;

    explicit BatchRun(async::event_loop& loop) : loop(loop) {}
};

/// A path a worker reported, as the user knows the file; empty for none.
inline void show_path(FileTable& files, std::string& path) {
    if(!path.empty()) {
        path = files.display_identity(path);
    }
}

/// Batch startup: the command's settings with the run's overrides
/// (`workers` for the project's), the session file logger, and the worker
/// pool; why the run cannot start, or has nothing to work on, else empty.
/// `log_tag` names the run's log after the subcommand.
inline std::string start_batch(BatchRun& run,
                               const BatchProject& batch,
                               std::uint32_t workers,
                               llvm::StringRef log_tag) {
    auto& project = run.project;
    run.files.spell_root(batch.root);
    project.root = CanonicalPath(batch.root);
    project.settings = batch.loaded.settings;
    auto& settings = project.settings;
    settings.workers.background_delay_ms = 0;
    if(workers != 0) {
        settings.workers.background = workers;
        settings.workers.max = workers;
    }

    logging::stderr_logger(log_tag);
    // A run with no file to work on says so before it writes anything
    // under the root, its session log or its cache directory: without a
    // database and a rule giving sources, only an earlier run's index
    // could name one.
    if(!fs::exists(settings.cache_dir)) {
        project.use_configuration(batch.loaded.configuration);
        if(!project.rules.declares_sources() && discovered_databases(project.root).empty()) {
            return std::format("Nothing to {}: {}", log_tag, project.why_no_members(batch.root));
        }
    }
    if(!settings.logging_dir.empty()) {
        auto session_dir = logging::start_session_log(settings.logging_dir);
        if(logging::file_logger(session_dir)) {
            LOG_INFO("clice {} ({}) runs {} on {}, pid {}",
                     clice::version,
                     clice::target,
                     log_tag,
                     batch.root,
                     sys::pid());
            if(auto source = built_from(); !source.empty()) {
                LOG_INFO("{}", source);
            }
            LOG_INFO("Session log directory: {}", session_dir);
            run.session_dir = std::move(session_dir);
        }
    }

    WorkerPoolOptions pool_opts;
    // Stateful workers host open documents; a batch run has none.
    pool_opts.stateful_count = 0;
    pool_opts.stateless_count = settings.workers.background_count();
    pool_opts.max_stateless = settings.workers.max_count();
    // A run has its units queued from the start: every worker starts at once.
    pool_opts.min_stateless = pool_opts.stateless_count;
    pool_opts.session_dir = run.session_dir;
    if(!run.pool.start(pool_opts)) {
        LOG_ANOMALY(WorkerSpawnFail, "Failed to start worker pool");
        return "the worker processes did not start";
    }
    return {};
}

/// The index database a batch run writes its index into: open, or opened
/// once the writer lock open() found held elsewhere comes free
/// (Project::wait_for_writer). Else why there is none: the run's whole
/// product would then die with it.
inline async::task<std::string> writes_index(Project& project, Project::Opened& opened) {
    auto& cache_dir = project.settings.cache_dir;
    if(project.index_waits) {
        auto lock = co_await project.wait_for_writer();
        if(!lock) {
            if(lock.error() == index::WriterLock::Refused::Unopenable) {
                co_return std::format(
                    "Cannot open the index writer lock under {}; give clice write access to it, "
                    "or set `cache_dir` in clice.toml to a directory it can write",
                    std::string_view(cache_dir));
            }
            co_return index::held_writer_message({.state = index::WriterStatus::State::Held,
                                                  .holder = index::WriterLock::holder(cache_dir)},
                                                 cache_dir);
        }
        auto joined = project.open_index(std::move(*lock), opened);
        if(!joined.empty()) {
            project.update_members(std::move(joined), {}, /*from_snapshot=*/true);
            opened.members = project.members();
        }
    }
    co_return opened.unwritable;
}

/// The shared tail of contract 2, then the pool.
inline async::task<> shutdown(BatchRun& run) {
    co_await run.project.shutdown();
    co_await run.pool.stop();
}

inline async::task<> checkpoints(BatchRun& run) {
    while(true) {
        // Time is the feature: the checkpoints' pace.
        co_await async::sleep(checkpoint_interval());
        co_await run.project.checkpoint();
    }
}

/// A batch run's signal handling and the order of its ending. Interruption
/// is judged only after the project shut down and the watchers finished: a
/// signal arriving while the final save/teardown ran must still report an
/// interruption, not a normal completion with exit code 0.
struct Lifetime {
    BatchRun& run;
    bool stop_requested = false;
    async::cancellation_source stop;
    async::task_group<> aux;

    explicit Lifetime(BatchRun& run) : run(run) {
        // Every signal stops gracefully: in-flight files are abandoned,
        // finished ones are persisted, and a rerun resumes from there. A
        // closed terminal sends SIGHUP.
        auto interrupt = [this] {
            LOG_INFO("Interrupted; saving indexing progress");
            stop.cancel();
        };
        aux.spawn(watch_termination(SIGINT, stop_requested, interrupt));
        aux.spawn(watch_termination(SIGTERM, stop_requested, interrupt));
        aux.spawn(watch_termination(sys::sighup, stop_requested, interrupt));
        aux.spawn(checkpoints(run));
        aux.spawn(run.files.disk.end_turns(run.loop));
    }

    /// Shuts the project down and stops the watchers; whether the run was
    /// interrupted.
    async::task<bool> finish() {
        co_await shutdown(run);
        aux.cancel();
        co_await aux.join();
        co_return stop_requested;
    }
};

/// How a run's index came up to date through the running server: the
/// server's pid and its answer.
struct ServerIndexed {
    std::uint32_t pid = 0;
    control::IndexResult result;
};

/// Bring the index of `project` up to date with the disk: through the
/// serving writer when a server holds the lock, else by a batch run of this
/// process, `on_progress` reporting it. Either runs a pass over the build
/// under the hash gate, so only units whose inputs changed are recompiled
/// — and an absent index gets built from nothing. An error when the server
/// refuses or does not answer; a batch run that finds another process
/// keeping the lock fails (BatchResult::exit_code).
inline std::expected<std::variant<ServerIndexed, BatchResult>, control::AskError>
    index_project(BatchProject project,
                  llvm::function_ref<void(const BatchProgress&)> on_progress) {
    auto& cache_dir = project.loaded.settings.cache_dir;
    auto writer = index::check_writer(cache_dir);
    switch(writer.state) {
        case index::WriterStatus::State::Server: {
            auto result = control::request_index(writer.endpoint, project.loaded.configuration);
            if(!result) {
                return std::unexpected(std::move(result.error()));
            }
            return ServerIndexed{.pid = writer.endpoint.pid, .result = std::move(*result)};
        }
        // A holder that cannot be asked — a batch run, a server on its way
        // out — may let go soon: the run waits for it (writes_index).
        case index::WriterStatus::State::Held:
        case index::WriterStatus::State::Free: break;
    }
    return run_batch_index({.project = std::move(project), .on_progress = on_progress});
}

/// Bring the index up to date with the disk before a --fresh answer
/// (index_project). Returns the units that failed to index, or why the
/// refresh could not run.
inline std::expected<std::vector<std::string>, std::string> refresh(const Spelling& root,
                                                                    const LoadedSettings& loaded) {
    auto report_progress = [](const BatchProgress& progress) {
        driver::println(stderr,
                        "indexing {}/{} units, {} failed{}",
                        progress.completed,
                        progress.total,
                        progress.failed,
                        progress.slow_units());
    };
    auto indexed = index_project({.root = root, .loaded = loaded}, report_progress);
    if(!indexed) {
        // The index on disk answers instead, as old as the server left it.
        if(indexed.error().unanswered) {
            LOG_WARN("{}; answering from the index as it was saved", indexed.error().message);
            return std::vector<std::string>();
        }
        return std::unexpected(std::move(indexed.error().message));
    }
    if(auto* server = std::get_if<ServerIndexed>(&*indexed)) {
        return std::move(server->result.failed);
    }
    auto& result = std::get<BatchResult>(*indexed);
    if(!result.completed) {
        return std::unexpected(result.interrupted ? std::string("indexing interrupted")
                                                  : std::move(*result.error));
    }
    if(result.unsaved) {
        return std::unexpected(
            result.save_error
                ? std::format("part of the index could not be persisted: {}", *result.save_error)
                : std::string("part of the index could not be persisted"));
    }
    if(result.damaged) {
        return std::unexpected(
            "the index database is damaged; it is discarded, and the next `clice index` "
            "rebuilds the index");
    }
    return std::move(result.failed);
}

/// Open the project `where` names with its index, read-only, and `build`
/// of its build, brought up to date with the disk first under --fresh
/// (refresh). The error is the answer's.
inline std::expected<std::unique_ptr<OpenedProject>, ProjectError>
    open_project(const ProjectOptions& where,
                 const FreshOption& fresh,
                 Project::OpenOptions::Load load) {
    auto read = read_project(where);
    if(!read) {
        return std::unexpected(std::move(read.error()));
    }
    auto& [root, loaded] = *read;
    std::vector<std::string> failed;
    if(fresh.fresh) {
        auto refreshed = refresh(root, loaded);
        if(!refreshed) {
            return std::unexpected(ProjectError{.message = std::move(refreshed.error())});
        }
        failed = std::move(*refreshed);
    }
    // LIMITATION: without --fresh the compilation database is not checked
    // against the index: after a change to compile_commands.json or
    // clice.toml alone, the sources unchanged, queries answer from the old
    // commands' index and report nothing stale.
    auto opened = open_index(root, std::move(loaded), load);
    if(opened) {
        (*opened)->failed = std::move(failed);
    }
    return opened;
}

/// The project `where` names with its index's tables bound, read-only, for
/// an analysis of the index. The error is the answer's.
inline std::expected<std::unique_ptr<OpenedProject>, ProjectError>
    open_for_analysis(const ProjectOptions& where) {
    auto read = read_project(where);
    if(!read) {
        return std::unexpected(std::move(read.error()));
    }
    auto& [root, loaded] = *read;
    return open_index(root, std::move(loaded), Project::OpenOptions::Load::Rules);
}

}  // namespace clice::driver
