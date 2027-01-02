module clice;

import :driver.driver;
import :driver.run;
import :feature.query;
import :index.database;
import :index.format;
import :index.project_index;
import :index.project_index.layout;
import :index.project_index.manifest;
import :index.project_index.records;
import :index.search;
import :index.search.layout;
import :index.search.locator;
import :index.shard;
import :index.shard.instantiations;
import :index.shard.layout;
import :project.background;
import :project.project;
import :server.control;
import :support.logging;
import :support.process;
import :support.signal;
import :support.text;

namespace clice::driver {

namespace {

KANNOTATE_TYPE(
    struct Stats,
    description = "What the persisted index holds: its sizes and how its records spread");
struct Stats {
    KANNOTATE(&limit, description = "How many of the largest file shards to list")
    std::uint32_t limit = 20;

    KANNOTATE(
        &variants,
        description = "Then every file shard with its variant count, one tab-separated line each")
    bool variants = false;

    ProjectOptions where;
};

KANNOTATE_TYPE(struct Symbol, description = "What the persisted index records about symbols");
struct Symbol {
    SymbolTarget target;
    ProjectOptions where;
};

KANNOTATE_TYPE(struct File,
               description = "A file's persisted records: variants, contributing units and counts");
struct File {
    FileTarget target;
    ProjectOptions where;
};

KANNOTATE_TYPE(
    struct Unit,
    description = "A translation unit's persisted manifest: include tree and contributions");
struct Unit {
    FileTarget target;
    ProjectOptions where;
};

KANNOTATE_TYPE(
    struct Pause,
    description =
        "Pause background indexing on a running server, or hold a pause lease while a command runs");
struct Pause {
    ProjectOptions where;

    KANNOTATE(&command,
              cli::rest = true,
              cli::meta_var = "<COMMAND>",
              description =
                  "Command to run after `--` while holding a pause lease; indexing resumes when it "
                  "exits")
    std::optional<std::vector<std::string>> command;
};

KANNOTATE_TYPE(struct Resume, description = "Resume background indexing on a running server");
struct Resume {
    ProjectOptions where;
};

KANNOTATE_TYPE(struct Index, description = "Index a project ahead of time");
struct Index {
    ProjectOptions where;
    JobsOption jobs;
    JsonReportOption report;
    KANNOTATE(&operation, cli::meta_var = "<operation>")
    std::optional<std::variant<Stats, Symbol, File, Unit, Pause, Resume>> operation;
};

/// The current pass's progress to the driver's callback; nothing before
/// the first pass has a total.
void report_progress(BatchRun& run, const BatchOptions& options) {
    auto& background = run.project.background_index;
    auto& pass = background.progress();
    if(!options.on_progress || pass.total == 0) {
        return;
    }
    auto failed = ranges::count_if(background.last_attempts(),
                                   [](const auto& entry) { return entry.second.failed; });
    BatchProgress progress{.completed = pass.completed,
                           .total = pass.total,
                           .failed = static_cast<std::size_t>(failed)};
    auto now = chrono::steady_clock::now();
    for(auto [unit, since]: run.project.compiling) {
        if(now - since > BatchProgress::slow_after) {
            progress.slow.push_back({
                .unit = run.project.file_table.display(unit),
                .seconds = chrono::duration_cast<chrono::seconds>(now - since).count(),
            });
        }
    }
    ranges::sort(progress.slow, ranges::greater{}, &BatchProgress::Slow::seconds);
    options.on_progress(progress);
}

/// A paced report on top of the pass boundaries: one unit can take
/// longer than the pace, and a run must not fall silent while it runs.
async::task<> progress_ticker(BatchRun& run, const BatchOptions& options) {
    constexpr auto pace = chrono::seconds(10);
    while(true) {
        // Time is the feature: the report's pace.
        co_await async::sleep(pace);
        report_progress(run, options);
    }
}

/// Test hook: CLICE_TEST_PAUSE="<units> <file>" parks a run once that many
/// units are indexed, nothing else dispatched, and creates the file, so a
/// test can signal the run at a known point.
struct TestPause {
    std::size_t units = 0;
    std::string file;
    bool reached = false;
};

std::optional<TestPause> test_pause() {
    auto value = env_string("CLICE_TEST_PAUSE");
    if(!value) {
        return std::nullopt;
    }
    auto [count, file] = llvm::StringRef(*value).split(' ');
    TestPause pause;
    if(count.getAsInteger(10, pause.units) || pause.units == 0 || file.empty()) {
        LOG_WARN("CLICE_TEST_PAUSE is '<units> <file>', not '{}'", *value);
        return std::nullopt;
    }
    pause.file = file.str();
    return pause;
}

async::task<> index_batch(BatchRun& run, const BatchOptions& options, BatchResult& result) {
    Timer timer;
    auto& project = run.project;
    auto& background = project.background_index;

    // The machine is the run's: every logical core, while memory admits
    // the units.
    auto& batch = options.project;
    auto unstarted =
        start_batch(run, batch, batch.workers != 0 ? batch.workers : sys::parallelism(), "index");
    result.session_dir = run.session_dir;
    if(!unstarted.empty()) {
        result.error = std::move(unstarted);
        result.exit_code = 2;
        // A failed later spawn leaves earlier workers and their I/O tasks
        // live; unstopped they keep the batch event loop spinning and the
        // command hangs instead of exiting.
        co_await run.pool.stop();
        co_return;
    }
    auto opened = project.open({
        .configuration = batch.loaded.configuration,
        .cache = Project::OpenOptions::Cache::Write,
    });

    // The command's whole product is the persisted index: without a database
    // (the cache cannot be used, another process keeps the index writer
    // lock) the run would only warm this process's memory and a rerun would
    // start from nothing — fail instead of pretending.
    if(auto unwritable = co_await writes_index(project, opened); !unwritable.empty()) {
        result.error = std::move(unwritable);
    } else if(opened.members.empty()) {
        result.error = std::format("Nothing to index: {}", project.why_no_members(batch.root));
    }
    if(result.error) {
        result.exit_code = 2;
        co_await shutdown(run);
        co_return;
    }

    auto progress = background.on_progress_changed.connect([&] {
        if(background.progress().stage != BackgroundIndex::Progress::Stage::Report) {
            report_progress(run, options);
        }
    });
    Signal<>::Connection parked;
    if(auto pause = test_pause()) {
        background.pause_after(pause->units);
        parked = background.on_progress_changed.connect([&background, pause = *pause]() mutable {
            if(!pause.reached && background.progress().completed >= pause.units) {
                pause.reached = true;
                if(auto error = fs::write_file(pause.file, "")) {
                    LOG_WARN("CLICE_TEST_PAUSE cannot create {}: {}", pause.file, error.message());
                }
            }
        });
    }
    background.start({.errors = true});
    Lifetime lifetime(run);
    lifetime.aux.spawn(progress_ticker(run, options));
    co_await async::with_token(background.wait_idle(), lifetime.stop.token());
    // The counts read every shard and symbol record: taken before the final
    // save, damage they meet first is discarded there like any other.
    if(!lifetime.stop_requested) {
        result.shard_count = project.index.shard_count();
        result.shard_bytes = project.index.shard_bytes();
        result.symbol_count = project.index.symbol_count();
        result.damaged = project.index.damaged();
    }
    auto interrupted = co_await lifetime.finish();
    // The shutdown save was the last retry for failed writes; whatever is
    // still dirty never reached disk and a rerun cannot resume from it.
    result.unsaved = project.has_unsaved_state();
    if(!project.save_error.empty()) {
        result.save_error = project.save_error;
    }
    if(interrupted) {
        result.interrupted = true;
        result.exit_code = 130;
        co_return;
    }

    result.completed = true;
    result.indexed_tus = background.indexed();
    for(auto& [unit, attempt]: background.last_attempts()) {
        auto shown = project.file_table.display(unit);
        if(attempt.too_big) {
            result.too_big.push_back({.unit = std::move(shown), .memory = *attempt.too_big});
        } else if(attempt.failed) {
            result.failed.push_back(std::move(shown));
        } else {
            auto& compiled = result.compiled_with_errors.emplace_back(
                BatchResult::UnitErrors{.unit = std::move(shown), .errors = attempt.errors});
            for(auto& error: compiled.errors) {
                show_path(project.file_table, error.file);
            }
        }
    }
    ranges::sort(result.failed);
    ranges::sort(result.too_big, {}, &BatchResult::TooBig::unit);
    ranges::sort(result.compiled_with_errors, {}, &BatchResult::UnitErrors::unit);
    if(!result.failed.empty() || !result.too_big.empty() || result.unsaved || result.damaged) {
        result.exit_code = 1;
    }
    result.seconds = timer.ms() / 1000.0;
    LOG_INFO("Indexed {} in {} ms, {} failed",
             counted(result.indexed_tus, "translation unit", "translation units"),
             timer.ms(),
             result.failed.size() + result.too_big.size());
}

int run_indexing(const ProjectOptions& where, std::uint32_t workers, bool json) {
    auto read = read_project(where);
    if(!read) {
        return print_error(read.error());
    }
    auto& [root, loaded] = *read;
    // Progress goes to stderr whatever the log level: a run spends most of
    // its time with nothing else to say, and the per-unit log lines exist
    // only at info level. The batch paces the reports, and a tick with the
    // counts unchanged is the heartbeat of a unit that takes longer than
    // the pace.
    auto started = chrono::steady_clock::now();
    auto report_progress = [&](const BatchProgress& progress) {
        driver::println(stderr,
                        "progress {}/{} units, {} failed, {:.0f}s elapsed{}",
                        progress.completed,
                        progress.total,
                        progress.failed,
                        chrono::duration<double>(chrono::steady_clock::now() - started).count(),
                        progress.slow_units());
    };
    auto indexed =
        index_project({.root = std::move(root), .loaded = std::move(loaded), .workers = workers},
                      report_progress);
    if(!indexed) {
        LOG_ERROR("{}", indexed.error().message);
        return 2;
    }
    if(auto* server = std::get_if<ServerIndexed>(&*indexed)) {
        // FIXME: the failed units come in the server's spelling of the
        // project, which differs from this command's when the server or the
        // command reaches the project through a symlink.
        auto& failed = server->result.failed;
        if(json) {
            print_json(server->result);
            return failed.empty() ? 0 : 1;
        }
        driver::println("Indexed through the running clice server (pid {}).", server->pid);
        if(!failed.empty()) {
            driver::println("{} failed to index (see the server log); the index is partial:",
                            counted(failed.size(), "translation unit", "translation units"));
            for(auto& path: failed) {
                driver::println("  {}", path);
            }
            return 1;
        }
        return 0;
    }
    auto& result = std::get<BatchResult>(*indexed);
    if(json) {
        print_json(result);
        return result.exit_code;
    }
    // What a save refused, when one did.
    auto refused = result.save_error ? std::format(": {}", *result.save_error) : std::string();
    if(result.interrupted) {
        if(result.unsaved) {
            driver::println(
                "Indexing interrupted; part of the progress could not be persisted{}. "
                "Rerun `clice index` to resume.",
                refused);
        } else {
            driver::println("Indexing interrupted; progress saved. Rerun `clice index` to resume.");
        }
        return result.exit_code;
    }
    if(!result.completed) {
        if(result.error) {
            LOG_ERROR("{}", *result.error);
        }
        if(!result.session_dir.empty()) {
            driver::println("Session log: {}", result.session_dir);
        }
        return result.exit_code;
    }
    if(result.damaged) {
        driver::println(
            "Indexed {} in {:.1f}s, but the index database is damaged: it is discarded, "
            "and the next `clice index` rebuilds the index.",
            counted(result.indexed_tus, "translation unit", "translation units"),
            result.seconds);
    } else {
        driver::println("Indexed {} in {:.1f}s: {} ({}), {}.",
                        counted(result.indexed_tus, "translation unit", "translation units"),
                        result.seconds,
                        counted(result.shard_count, "file shard", "file shards"),
                        format_bytes(result.shard_bytes),
                        counted(result.symbol_count, "symbol", "symbols"));
    }
    if(!result.compiled_with_errors.empty()) {
        driver::println(
            "{} compiled with errors; the index holds what parsed:",
            counted(result.compiled_with_errors.size(), "translation unit", "translation units"));
        for(auto& [unit, errors]: result.compiled_with_errors) {
            auto& first = errors.front();
            driver::println("  {}", unit);
            driver::println("    {}{}",
                            location(first.file, first.line, first.column),
                            first.message);
            if(errors.size() > 1) {
                driver::println("    and {}",
                                counted(errors.size() - 1, "more error", "more errors"));
            }
        }
    }
    if(!result.failed.empty()) {
        driver::println("{} failed to index (see the log); the index is partial:",
                        counted(result.failed.size(), "translation unit", "translation units"));
        for(auto& path: result.failed) {
            driver::println("  {}", path);
        }
    }
    if(!result.too_big.empty()) {
        driver::println("{} did not fit in memory, even run alone; the index is partial:",
                        counted(result.too_big.size(), "translation unit", "translation units"));
        for(auto& [unit, memory]: result.too_big) {
            driver::println("  {} (reached {})", unit, format_bytes(memory));
        }
    }
    if(result.unsaved) {
        driver::println("Part of the index could not be persisted{}.", refused);
    }
    if(!result.session_dir.empty()) {
        driver::println("Session log: {}", result.session_dir);
    }
    return result.exit_code;
}

std::string format_hash(std::uint64_t hash) {
    return std::format("#{:016x}", hash);
}

/// Milliseconds since the epoch as a local wall-clock timestamp.
std::string format_time(std::uint64_t epoch_ms) {
    auto time = chrono::system_clock::time_point(chrono::milliseconds(epoch_ms));
    auto local = sys::local_time(time).value_or(std::tm{});
    char timestamp[32];
    std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &local);
    return timestamp;
}

/// Counts bucketed by powers of two: 0, 1, 2-3, 4-7, ... — the shape of
/// the long-tailed distributions the index has (references per symbol,
/// variants per file).
struct Histogram {
    constexpr static std::size_t buckets = 12;

    std::array<std::uint64_t, buckets> counts{};
    std::uint64_t total = 0;

    void add(std::uint64_t value) {
        counts[std::min<std::size_t>(std::bit_width(value), buckets - 1)] += 1;
        total += 1;
    }

    static std::string label(std::size_t bucket) {
        if(bucket <= 1) {
            return std::to_string(bucket);
        }
        auto low = std::uint64_t(1) << (bucket - 1);
        if(bucket == buckets - 1) {
            return std::format("{}+", low);
        }
        return std::format("{}-{}", low, low * 2 - 1);
    }

    void print() const {
        for(std::size_t bucket = 0; bucket < buckets; bucket += 1) {
            if(counts[bucket] == 0) {
                continue;
            }
            driver::println("  {:>8}  {:>9}  {:>5.1f}%",
                            label(bucket),
                            counts[bucket],
                            total != 0 ? 100.0 * static_cast<double>(counts[bucket]) /
                                             static_cast<double>(total)
                                       : 0.0);
        }
    }
};

struct ShardStat {
    std::string path;
    std::uint64_t bytes = 0;
    std::size_t variants = 0;
    std::uint64_t occurrences = 0;
    std::uint64_t relations = 0;
};

struct InstantiationStat {
    std::string path;
    std::uint64_t bytes = 0;
    std::size_t resolutions = 0;
    std::uint64_t records = 0;
    std::size_t keys = 0;
};

constexpr std::pair<index::BlobKind, llvm::StringLiteral> stored_kinds[] = {
    {index::BlobKind::Shard,              "file shards"         },
    {index::BlobKind::InstantiationShard, "instantiation shards"},
    {index::BlobKind::TUManifest,         "manifests"           },
    {index::BlobKind::Symbol,             "symbols"             },
    {index::BlobKind::SharedLocal,        "shared locals"       },
    {index::BlobKind::File,               "files"               },
    {index::BlobKind::Dependents,         "dependents"          },
    {index::BlobKind::Internals,          "internal names"      },
    {index::BlobKind::Path,               "paths"               },
    {index::BlobKind::Version,            "versions"            },
    {index::BlobKind::Header,             "header"              },
    {index::BlobKind::SearchSegment,      "search segments"     },
    {index::BlobKind::Members,            "cdb"                 },
    {index::BlobKind::PrecompiledRecords, "precompiled records" },
    {index::BlobKind::ContextChoices,     "contexts"            },
};

/// The blobs of one kind stored in the database, whether the loaded index
/// uses them or not.
struct StoredBlobs {
    std::uint64_t count = 0;
    std::uint64_t bytes = 0;
};

struct StatsResult {
    std::vector<ShardStat> shards;
    index::FieldBytes shard_fields;
    std::uint64_t shard_bytes = 0;
    std::uint64_t occurrences = 0;
    std::uint64_t relations = 0;
    std::uint64_t symbol_bytes = 0;
    index::FieldBytes symbol_fields;
    std::uint64_t search_bytes = 0;
    index::FieldBytes search_fields;
    std::uint64_t manifest_bytes = 0;
    index::FieldBytes manifest_fields;
    std::uint64_t units = 0;
    Histogram references_per_symbol;
    Histogram name_lengths;
    Histogram variants_per_shard;

    std::vector<InstantiationStat> instantiations;
    index::FieldBytes instantiation_fields;
    std::uint64_t instantiation_bytes = 0;
    std::uint64_t resolutions = 0;
    std::uint64_t records = 0;
    std::uint64_t keys = 0;
    /// Keys whose instantiation resolves nothing in its file.
    std::uint64_t empty_keys = 0;
    /// (unit, file) pairs the manifests list, and the distinct uses the
    /// instantiation shards store for them.
    std::uint64_t unit_uses = 0;
    std::uint64_t stored_uses = 0;
    /// Per template, how many of its instantiations the shards key.
    llvm::DenseMap<index::SymbolHash, std::uint32_t> keys_per_template;

    std::optional<index::PageUsage> usage;
    /// Parallel to stored_kinds.
    std::array<StoredBlobs, std::size(stored_kinds)> stored;
};

StatsResult collect_stats(Project& project) {
    StatsResult stats;
    auto& project_index = project.index;

    project_index.for_each_indexed_file([&](Fid path_id, std::uint64_t) {
        auto* shard = project_index.shard(path_id);
        if(!shard) {
            return;
        }
        ShardStat stat{.path = project.file_table.display(path_id),
                       .bytes = shard->bytes().size(),
                       .variants = shard->variants().size()};
        shard->for_each_occurrence([&](const index::Occurrence&) {
            stat.occurrences += 1;
            return true;
        });
        shard->for_each_relation([&](index::SymbolHash, const index::Relation&) {
            stat.relations += 1;
            return true;
        });
        stats.shard_bytes += stat.bytes;
        stats.occurrences += stat.occurrences;
        stats.relations += stat.relations;
        stats.variants_per_shard.add(stat.variants);
        index::measure_blob<index::ShardBlob>(shard->bytes(), stats.shard_fields);
        stats.shards.push_back(stat);

        auto* instantiations = project_index.instantiation_shard(path_id);
        if(!instantiations) {
            return;
        }
        InstantiationStat held{.path = project.file_table.display(path_id),
                               .bytes = instantiations->bytes().size(),
                               .resolutions = instantiations->resolutions().size(),
                               .keys = instantiations->keys().size()};
        instantiations->for_each_record([&](const index::InstantiationRecord&) {
            held.records += 1;
            return true;
        });
        instantiations->for_each_key([&](const index::InstantiationShard::Key& key) {
            stats.empty_keys += key.resolution ? 0 : 1;
            stats.keys_per_template[key.pattern] += 1;
            return true;
        });
        index::measure_blob<index::InstantiationShardBlob>(instantiations->bytes(),
                                                           stats.instantiation_fields);
        stats.instantiation_bytes += held.bytes;
        stats.stored_uses += instantiations->uses().size();
        stats.resolutions += held.resolutions;
        stats.records += held.records;
        stats.keys += held.keys;
        stats.instantiations.push_back(std::move(held));
    });
    ranges::sort(stats.shards, ranges::greater{}, &ShardStat::bytes);
    ranges::sort(stats.instantiations, ranges::greater{}, &InstantiationStat::bytes);

    project_index.for_each_symbol(
        [&](index::SymbolHash, const index::SymbolView& symbol, std::uint32_t references) {
            stats.references_per_symbol.add(references);
            stats.name_lengths.add(symbol.name.size());
            return true;
        });
    project_index.for_each_unit([&](Fid tu) {
        if(auto manifest = project_index.manifest(tu)) {
            stats.units += 1;
            stats.unit_uses += manifest->instantiations.size();
        }
    });
    auto& db = *project.database;
    db.for_each(index::BlobKind::TUManifest, [&](llvm::StringRef, index::ReadBlob blob) {
        stats.manifest_bytes += blob.buffer->getBufferSize();
        index::measure_blob<index::TUManifestBlob>(blob.buffer->getBuffer(), stats.manifest_fields);
        return true;
    });
    db.for_each(index::BlobKind::Symbol, [&](llvm::StringRef, index::ReadBlob blob) {
        stats.symbol_bytes += blob.buffer->getBufferSize();
        index::measure_symbol(blob.buffer->getBuffer(), stats.symbol_fields);
        return true;
    });
    db.for_each(index::BlobKind::SearchSegment, [&](llvm::StringRef, index::ReadBlob blob) {
        stats.search_bytes += blob.buffer->getBufferSize();
        index::measure_blob<index::SearchIndexBlob>(blob.buffer->getBuffer(), stats.search_fields);
        return true;
    });

    stats.usage = db.usage();
    for(auto [i, kind]: views::enumerate(views::keys(stored_kinds))) {
        auto& stored = stats.stored[i];
        db.for_each_key(kind, [&](llvm::StringRef key) {
            if(auto blob = db.read(kind, key)) {
                stored.count += 1;
                stored.bytes += blob.buffer->getBufferSize();
            }
        });
    }
    return stats;
}

/// Field by field, largest first; framing is what the fields leave of the
/// blobs' size.
void print_fields(llvm::StringRef title, const index::FieldBytes& bytes, std::uint64_t whole) {
    auto print_line = [whole](llvm::StringRef name, std::uint64_t size) {
        double share =
            whole != 0 ? 100.0 * static_cast<double>(size) / static_cast<double>(whole) : 0.0;
        driver::println("  {:<32} {:>10}  {:>5.1f}%", name, format_bytes(size), share);
    };
    auto sorted = bytes.fields;
    ranges::stable_sort(sorted, ranges::greater{}, &std::pair<std::string, std::uint64_t>::second);
    std::uint64_t measured = 0;
    driver::println();
    driver::println("{} by field ({}):", title, format_bytes(whole));
    for(auto& [name, size]: sorted) {
        measured += size;
        if(size != 0) {
            print_line(name, size);
        }
    }
    print_line("(framing)", whole > measured ? whole - measured : 0);
}

void print_stats(const Project& project, const StatsResult& stats, std::uint32_t top) {
    auto& project_index = project.index;

    auto configuration = project.rules.configuration();
    driver::println("Index cache: {}",
                    index::database_directory(*project.store, project.database_key));
    if(!configuration.empty()) {
        driver::println("Configuration: {}", configuration);
    }
    driver::println("Translation units: {} (manifests {}), {} internal symbols spanning files",
                    stats.units,
                    format_bytes(stats.manifest_bytes),
                    project.database->count(index::BlobKind::SharedLocal));
    driver::println("File shards: {} ({}), {} occurrences, {} relations",
                    stats.shards.size(),
                    format_bytes(stats.shard_bytes),
                    stats.occurrences,
                    stats.relations);
    driver::println(
        "Instantiation shards: {} ({}), {} resolutions, {} records, {} keys ({} resolve "
        "nothing), {} uses by units ({} stored)",
        stats.instantiations.size(),
        format_bytes(stats.instantiation_bytes),
        stats.resolutions,
        stats.records,
        stats.keys,
        stats.empty_keys,
        stats.unit_uses,
        stats.stored_uses);
    driver::println("Global symbols: {}, file versions: {}",
                    project_index.symbol_count(),
                    project.file_table.versions.size());
    driver::println("Search index: {} symbols in {} ({}), {} merged since the newest run",
                    project.index.search_index().size(),
                    counted(project.index.search_index().run_count(), "run", "runs"),
                    format_bytes(stats.search_bytes),
                    project.index.search_pending().size());
    if(project_index.damaged()) {
        driver::println("Warning: {}", project.damaged_index_error());
    }

    if(auto& usage = stats.usage) {
        auto pages = [&](std::uint64_t count) {
            return format_bytes(count * usage->page_size);
        };
        driver::println();
        driver::println("Database file: {} in {} pages", pages(usage->pages), pages(1));
        driver::println("  {:<24} {:>10}", "tree pages", pages(usage->tree_pages));
        driver::println("  {:<24} {:>10}", "large values", pages(usage->overflow_pages));
        driver::println("  {:<24} {:>10}", "free pages", pages(usage->free_pages));
    }
    driver::println();
    driver::println("Stored blobs by kind:");
    for(auto [i, label]: views::enumerate(views::values(stored_kinds))) {
        auto& stored = stats.stored[i];
        driver::println("  {:<24} {:>10}  {:>7}", label, format_bytes(stored.bytes), stored.count);
    }

    print_fields("File shards", stats.shard_fields, stats.shard_bytes);
    print_fields("Instantiation shards", stats.instantiation_fields, stats.instantiation_bytes);
    print_fields("Manifests", stats.manifest_fields, stats.manifest_bytes);
    print_fields("Symbol records", stats.symbol_fields, stats.symbol_bytes);
    print_fields("Search segments", stats.search_fields, stats.search_bytes);

    driver::println();
    driver::println("Symbols by reference file count:");
    stats.references_per_symbol.print();
    driver::println();
    driver::println("Symbols by name length:");
    stats.name_lengths.print();
    driver::println();
    driver::println("File shards by variant count:");
    stats.variants_per_shard.print();

    driver::println();
    driver::println("Top {} file shards by size:", std::min<std::size_t>(top, stats.shards.size()));
    for(auto& stat: stats.shards | views::take(top)) {
        driver::println("  {:>10}  {:>4} variants  {:>9} occurrences  {:>9} relations  {}",
                        format_bytes(stat.bytes),
                        stat.variants,
                        stat.occurrences,
                        stat.relations,
                        stat.path);
    }

    driver::println();
    driver::println("Top {} instantiation shards by size:",
                    std::min<std::size_t>(top, stats.instantiations.size()));
    for(auto& stat: stats.instantiations | views::take(top)) {
        driver::println("  {:>10}  {:>6} resolutions  {:>8} records  {:>7} keys  {}",
                        format_bytes(stat.bytes),
                        stat.resolutions,
                        stat.records,
                        stat.keys,
                        stat.path);
    }

    std::vector<std::pair<std::uint32_t, index::SymbolHash>> templates;
    for(auto [pattern, count]: stats.keys_per_template) {
        templates.emplace_back(count, pattern);
    }
    ranges::sort(templates, ranges::greater{});
    driver::println();
    driver::println("Top {} templates by instantiations:",
                    std::min<std::size_t>(top, templates.size()));
    for(auto [count, pattern]: templates | views::take(top)) {
        auto identity = project_index.find_symbol(pattern);
        driver::println("  {:>8}  {}", count, identity ? identity->name : llvm::StringRef("?"));
    }
}

/// Every file shard with its variant count, most variants first — the
/// machine-readable form for cross-run comparisons.
void print_variants(const StatsResult& stats) {
    auto by_variants = stats.shards;
    ranges::stable_sort(by_variants, ranges::greater{}, &ShardStat::variants);
    driver::println();
    driver::println("variants\tpath");
    for(auto& stat: by_variants) {
        driver::println("{}\t{}", stat.variants, stat.path);
    }
}

int run_stats(Project& project, std::uint32_t top, bool variants) {
    auto stats = collect_stats(project);
    if(stats.units == 0 && stats.shards.empty()) {
        driver::println("Index is empty; run `clice index` to build it.");
        return 0;
    }
    print_stats(project, stats, top);
    if(variants) {
        print_variants(stats);
    }
    return 0;
}

std::string flag_names(index::SymbolFlags flags) {
    llvm::SmallVector<llvm::StringRef> names;
    constexpr std::pair<index::SymbolFlags, llvm::StringRef> bits[] = {
        {index::SymbolFlags::HasDefinition,      "HasDefinition"     },
        {index::SymbolFlags::Template,           "Template"          },
        {index::SymbolFlags::Specialization,     "Specialization"    },
        {index::SymbolFlags::Deprecated,         "Deprecated"        },
        {index::SymbolFlags::InlineNamespace,    "InlineNamespace"   },
        {index::SymbolFlags::Unnamed,            "Unnamed"           },
        {index::SymbolFlags::SpelledInMacro,     "SpelledInMacro"    },
        {index::SymbolFlags::SystemHeader,       "SystemHeader"      },
        {index::SymbolFlags::Completable,        "Completable"       },
        {index::SymbolFlags::Exported,           "Exported"          },
        {index::SymbolFlags::AnonymousScope,     "AnonymousScope"    },
        {index::SymbolFlags::AnonymousNamespace, "AnonymousNamespace"},
        {index::SymbolFlags::TemplateParameter,  "TemplateParameter" },
    };
    for(auto [bit, name]: bits) {
        if(index::has_flag(flags, bit)) {
            names.push_back(name);
        }
    }
    return llvm::join(names, ",");
}

llvm::StringRef kind_name(SymbolKind kind) {
    return meta::enum_name(static_cast<SymbolKind::Kind>(kind), "Invalid");
}

/// What the index records about every symbol `text`, a locator, names:
/// an id its symbol, whether a file places it or not; anything else what
/// `clice query` finds for it, a name every symbol spelling it whole.
int run_show_symbol(Project& project, llvm::StringRef text) {
    auto locator = index::Locator::parse(text);
    if(!locator) {
        LOG_ERROR("{}", locator.error());
        return 1;
    }
    auto& query = project.index_query;

    // Each match with the file it was found in: a symbol below external
    // scope is known to the files holding it.
    struct Match {
        index::SymbolHash hash;
        Fid anchor;
    };

    std::vector<Match> matches;
    auto ctx = query_context(project);
    auto handle = locator->handle;
    auto paths = locator->paths;
    auto named = feature::query::named_symbols(ctx, std::move(*locator));
    if(named) {
        for(auto& located: *named) {
            matches.push_back({located.symbol.hash, located.site.file});
        }
    } else if(handle) {
        // An id names its symbol whether a file places it or not, its path
        // the file holding its entries.
        Fid anchor;
        if(!paths.empty()) {
            anchor = project.file_table.intern(Spelling(paths.front(), Spelling::cwd()));
        }
        matches.push_back({*handle, anchor});
    } else {
        driver::println("{}: {}", std::string_view(text), named.error());
        return 1;
    }
    int rc = 0;
    for(auto [hash, anchor]: matches) {
        auto info = query.symbol_info(hash, anchor);
        if(!info) {
            driver::println("{}: no table knows this hash", index::symbol_id(hash));
            rc = 1;
            continue;
        }
        driver::println("symbol {}  kind={}  name={}  args={}  qualified={}  flags={}  form={}",
                        index::symbol_id(hash),
                        kind_name(info->kind),
                        info->name,
                        info->args,
                        query.qualified_name(hash, anchor),
                        flag_names(info->flags),
                        meta::enum_name(index::name_form(info->flags), "Other"));
        // Persisted parents can form a cycle: the records only reject
        // reserved values.
        llvm::DenseSet<index::SymbolHash> visited{hash};
        for(auto parent = info->parent; parent != 0 && visited.insert(parent).second;) {
            auto scope = query.symbol_info(parent, anchor);
            if(!scope) {
                driver::println("  parent {}: unknown", index::symbol_id(parent));
                break;
            }
            driver::println("  parent {}  kind={}  name={}",
                            index::symbol_id(parent),
                            kind_name(scope->kind),
                            scope->display_name());
            parent = scope->parent;
        }
        if(auto symbol = project.index.find_symbol(hash)) {
            driver::println("  scope={}  file={}  reference files={}",
                            meta::enum_name(symbol->scope, "External"),
                            symbol->file == index::no_file
                                ? "-"
                                : project.file_table.display(Fid{symbol->file}),
                            project.index.reference_count(hash));
        } else {
            driver::println("  scope=local (no symbol record)");
        }

        struct Counts {
            std::size_t definitions = 0;
            std::size_t declarations = 0;
            std::size_t references = 0;
        };

        // Straight from every shard: the query's fan-out follows the symbol
        // records' reference files, which a file-local symbol has none of.
        std::map<std::string, Counts> per_file;
        project.index.for_each_indexed_file([&](Fid path_id, std::uint64_t) {
            auto* shard = project.index.shard(path_id);
            if(!shard) {
                return;
            }
            Counts counts;
            for(auto [kind, total]: {
                    std::pair{RelationKind::Definition,  &counts.definitions },
                    std::pair{RelationKind::Declaration, &counts.declarations},
                    std::pair{RelationKind::Reference,   &counts.references  },
            }) {
                shard->relations_of(hash, kind, [total](const index::Relation&) {
                    *total += 1;
                    return true;
                });
            }
            if(counts.definitions != 0 || counts.declarations != 0 || counts.references != 0) {
                auto& entry = per_file[project.file_table.display(path_id)];
                entry.definitions += counts.definitions;
                entry.declarations += counts.declarations;
                entry.references += counts.references;
            }
        });
        for(auto& [path, counts]: per_file) {
            driver::println("  {}: definitions={} declarations={} references={}",
                            path,
                            counts.definitions,
                            counts.declarations,
                            counts.references);
        }
    }
    return rc;
}

int run_show_file(Project& project, llvm::StringRef argument) {
    Spelling path(argument, Spelling::cwd());
    // Interning only names the file: the index reads its records by name.
    auto file = project.file_table.intern(path);
    auto* found = project.index.shard(file);
    if(!found) {
        driver::println("No entries for {} in the index.",
                        project.file_table.display(CanonicalPath(path)));
        return 1;
    }
    auto& shard = *found;
    driver::println("file {}", project.file_table.display(file));
    driver::println("  blob={}  content size={}  content hash={}",
                    format_bytes(shard.bytes().size()),
                    shard.content_size(),
                    format_hash(shard.content_hash()));

    // Which unit contributed which variant, from the dependents record.
    std::map<std::uint64_t, std::vector<std::string>> contributors;
    project.index.for_each_contribution(file, [&](Fid tu, std::uint64_t hash) {
        contributors[hash].push_back(project.file_table.display(tu));
    });
    auto variants = shard.variants();
    driver::println("  variants={}", variants.size());
    for(auto hash: variants) {
        auto& units = contributors[hash];
        ranges::sort(units);
        driver::println("    {}  contributed by {}",
                        format_hash(hash),
                        counted(units.size(), "unit", "units"));
        for(auto& unit: units) {
            driver::println("      {}", unit);
        }
    }

    llvm::DenseSet<index::SymbolHash> symbols;
    std::size_t occurrences = 0;
    shard.for_each_occurrence([&](const index::Occurrence& occurrence) {
        symbols.insert(occurrence.target);
        occurrences += 1;
        return true;
    });
    std::map<llvm::StringRef, std::size_t> by_kind;
    std::size_t relations = 0;
    shard.for_each_relation([&](index::SymbolHash symbol, const index::Relation& relation) {
        symbols.insert(symbol);
        if(relation.target != 0 && !RelationKind(relation.kind).carries_extent()) {
            symbols.insert(relation.target);
        }
        by_kind[meta::enum_name(relation.kind, "Invalid")] += 1;
        relations += 1;
        return true;
    });
    std::vector<std::pair<index::SymbolHash, index::SymbolView>> locals;
    shard.for_each_local_symbol([&](index::SymbolHash hash, const index::SymbolView& identity) {
        locals.emplace_back(hash, identity);
        return true;
    });
    driver::println("  symbols={}  local symbols={}  occurrences={}  relations={}",
                    symbols.size(),
                    locals.size(),
                    occurrences,
                    relations);
    for(auto& [kind, count]: by_kind) {
        driver::println("    {}={}", kind, count);
    }
    for(auto& [hash, identity]: locals) {
        driver::println("    local {}  kind={}  name={}{}",
                        index::symbol_id(hash),
                        kind_name(identity.kind),
                        identity.name,
                        identity.args);
    }
    return 0;
}

std::string version_path(const FileTable& files, VersionID version) {
    return files.display(files.version(version).fid);
}

std::size_t print_include_node(const FileTable& files,
                               llvm::StringRef unit,
                               const index::TUManifest& manifest,
                               llvm::ArrayRef<std::vector<std::uint32_t>> children,
                               std::uint32_t node,
                               std::size_t depth) {
    std::size_t printed = 1;
    auto& entry = manifest.nodes[node];
    auto includer = entry.parent == index::no_node
                        ? std::string(unit)
                        : version_path(files, VersionID{manifest.nodes[entry.parent].file});
    driver::println("    {:{}}{}  {} at {}:{}",
                    "",
                    depth * 2,
                    version_path(files, VersionID{entry.file}),
                    entry.skipped ? "skipped" : "included",
                    includer,
                    entry.line);
    for(auto child: children[node]) {
        printed += print_include_node(files, unit, manifest, children, child, depth + 1);
    }
    return printed;
}

int run_show_tu(Project& project, llvm::StringRef argument) {
    Spelling path(argument, Spelling::cwd());
    auto& files = project.file_table;
    auto tu = files.intern(path);
    auto& project_index = project.index;
    auto found = project_index.manifest(tu);
    if(!found) {
        driver::println("No manifest for {} in the index.", files.display(CanonicalPath(path)));
        return 1;
    }
    auto& manifest = *found;
    auto unit = files.display(tu);
    driver::println("translation unit {}", unit);
    driver::println("  built at {}  content hash={}",
                    format_time(manifest.built_at),
                    format_hash(files.version(manifest.tu_version).content_hash));

    driver::println("  contributions={}", manifest.contributions.size());
    for(auto& [version, hash]: manifest.contributions) {
        driver::println("    {}  {}", format_hash(hash), version_path(files, version));
    }

    // The include tree, children under their parent in node order; a
    // node's line is the directive's line in the file that includes it.
    driver::println("  include tree ({}):", counted(manifest.nodes.size(), "node", "nodes"));
    std::vector<std::vector<std::uint32_t>> children(manifest.nodes.size() + 1);
    for(std::uint32_t i = 0; i < manifest.nodes.size(); i += 1) {
        auto parent = manifest.nodes[i].parent;
        children[parent == index::no_node ? manifest.nodes.size() : parent].push_back(i);
    }
    std::size_t printed = 0;
    for(auto root: children.back()) {
        printed += print_include_node(files, unit, manifest, children, root, 0);
    }
    // A manifest is accepted with in-range parents only; a cycle hangs off
    // no root and would otherwise vanish from the listing.
    if(printed != manifest.nodes.size()) {
        driver::println("    {} unreachable from the root (cyclic parents)",
                        counted(manifest.nodes.size() - printed, "node", "nodes"));
        return 1;
    }
    return 0;
}

/// Open the persisted index of the project, every file served as it was
/// indexed, and hand it to `run`, which reads it.
template <typename Run>
int read_index(const ProjectOptions& where, Run run) {
    auto read = read_project(where);
    if(!read) {
        return print_error(read.error());
    }
    auto& [root, loaded] = *read;
    auto opened = open_index(root,
                             std::move(loaded),
                             Project::OpenOptions::Load::Rules,
                             /*check_disk=*/false);
    if(!opened) {
        return print_error(opened.error());
    }
    auto& project = (*opened)->project;
    auto rc = run(project);
    // A damaged record reads as missing, its log line the only trace: what
    // was printed is no answer automation may take as one.
    return project.index.damaged() ? 1 : rc;
}

int run(Stats& stats) {
    return read_index(stats.where, [&](Project& project) {
        return run_stats(project, stats.limit, stats.variants);
    });
}

int run(Symbol& symbol) {
    return read_index(symbol.where, [&](Project& project) {
        return run_show_symbol(project, symbol.target.locator);
    });
}

int run(File& file) {
    return read_index(file.where,
                      [&](Project& project) { return run_show_file(project, file.target.path); });
}

int run(Unit& unit) {
    return read_index(unit.where,
                      [&](Project& project) { return run_show_tu(project, unit.target.path); });
}

int run(Pause& pause) {
    if(pause.command && pause.command->empty()) {
        LOG_ERROR("missing command after '--'");
        return 2;
    }
    auto read = read_project(pause.where);
    if(!read) {
        return print_error(read.error());
    }
    auto& [root, loaded] = *read;
    auto writer = index::check_writer(loaded.settings.cache_dir);
    if(pause.command) {
        std::optional<index::ServerEndpoint> endpoint;
        if(writer.state == index::WriterStatus::State::Server) {
            endpoint = writer.endpoint;
        } else if(writer.state == index::WriterStatus::State::Held) {
            LOG_WARN("{}; running command without pausing",
                     index::held_writer_message(writer, loaded.settings.cache_dir));
        }
        return control::run_with_lease(endpoint, *pause.command);
    }
    if(writer.state == index::WriterStatus::State::Held) {
        LOG_ERROR("{}", index::held_writer_message(writer, loaded.settings.cache_dir));
        return 2;
    }
    if(writer.state != index::WriterStatus::State::Server) {
        driver::println("No running clice server for this project.");
        return 0;
    }
    if(auto paused = control::request_pause(writer.endpoint); !paused) {
        LOG_ERROR("{}", paused.error().message);
        return 2;
    }
    driver::println("Paused background indexing on clice server (pid {}).", writer.endpoint.pid);
    return 0;
}

int run(Resume& resume) {
    auto read = read_project(resume.where);
    if(!read) {
        return print_error(read.error());
    }
    auto& [root, loaded] = *read;
    auto writer = index::check_writer(loaded.settings.cache_dir);
    if(writer.state == index::WriterStatus::State::Held) {
        LOG_ERROR("{}", index::held_writer_message(writer, loaded.settings.cache_dir));
        return 2;
    }
    if(writer.state != index::WriterStatus::State::Server) {
        driver::println("No running clice server for this project.");
        return 0;
    }
    if(auto resumed = control::request_resume(writer.endpoint); !resumed) {
        LOG_ERROR("{}", resumed.error().message);
        return 2;
    }
    driver::println("Resumed background indexing on clice server (pid {}).", writer.endpoint.pid);
    return 0;
}

int run(Index& index) {
    return run_indexing(index.where, index.jobs.jobs, index.report.json);
}

[[maybe_unused]] const bool added = cli::add_command<Subcommands>(dispatch<Index>);

}  // namespace

BatchResult run_batch_index(const BatchOptions& options) {
    async::event_loop loop;
    BatchRun run(loop);
    BatchResult result;
    loop.schedule(index_batch(run, options, result));
    loop.run();
    return result;
}

}  // namespace clice::driver
