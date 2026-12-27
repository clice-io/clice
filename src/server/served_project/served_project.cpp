module clice;

import :command.table;
import :index.database;
import :index.project_index;
import :index.database.writer_lock;
import :project.background;
import :project.discovery;
import :project.graph.task_graph;
import :project.project;
import :server.client;
import :server.control;
import :server.master;
import :server.served_project;
import :settings.settings;
import :support.logging;
import :support.process;
import :support.text;
import :support.version;
import :vfs.cache_store;
import :vfs.path;
import :worker.protocol;
import :worker.test_hooks;

namespace clice {

ServedProject::ServedProject(MasterServer& server, CanonicalPath root) :
    server(server), project(server.files, std::move(root), &server.loop, &server.pool) {
    auto& background = project.background_index;
    progress_conn = background.on_progress_changed.connect(
        [this] { this->server.index_progress_changed(*this); });
    pause_conn = background.on_pause_changed.connect([this] {
        if(this->server.shutting_down()) {
            return;
        }
        if(started && !broken() && !project.background_index.pass_allowed()) {
            llvm::SmallVector<Fid> switched;
            for(auto& [path_id, document]: documents) {
                if(!document.compiles && !query().serving(path_id)) {
                    start_compiling(path_id);
                    if(document.compiles) {
                        switched.push_back(path_id);
                    }
                }
            }
            if(!switched.empty()) {
                if(auto* client = this->server.client) {
                    client->index_changed(switched);
                }
            }
        }
        this->server.indexing_state_changed();
    });
    attempt_conn = background.on_attempt_finished.connect([this](Fid path_id) {
        auto* document = find_document(path_id);
        if(!document) {
            return;
        }
        if(!document->compiles && !query().serving(path_id)) {
            start_compiling(path_id);
            // The editor holds what the index gave while the attempt ran,
            // nothing: it pulls again, from the compile now.
            if(auto* client = this->server.client) {
                client->index_changed({path_id});
            }
        }
        show_skipped_diagnostics(path_id);
    });
    index_conn = project.on_index_changed.connect([this](llvm::ArrayRef<Fid> path_ids) {
        // The AST's answers take the file's other contexts from these
        // shards, and documents without a current file index serve them
        // (freshness clause 4): the client asks again for what it pulled.
        bool completed = false;
        llvm::SmallVector<Fid> reading;
        for(auto id: path_ids) {
            completed |= merge_again(id);
            if(find_document(id) && !index_current(id)) {
                reading.push_back(id);
            }
        }
        auto* client = this->server.client;
        if(!client) {
            return;
        }
        if(completed) {
            client->refresh();
        } else {
            client->index_changed(reading);
        }
    });
    metadata_conn = project.on_metadata_changed.connect([this] { schedule_metadata_flush(); });
}

ServedProject::~ServedProject() = default;

namespace {

/// Where a problem of the settings is, as compilers name a place, its file
/// spelled `file`.
std::string place(llvm::StringRef file, const SettingsIssue& issue) {
    return issue.line == 0 ? file.str() : std::format("{}:{}:{}", file, issue.line, issue.column);
}

/// Log where the project's settings came from and what they change from
/// the defaults, each with where it is set.
void log_settings(const Project& project,
                  llvm::ArrayRef<SettingsFile> files,
                  llvm::ArrayRef<ChangedSetting> changed,
                  bool overlay) {
    std::vector<std::string> sources;
    for(auto& file: files) {
        sources.push_back(file.path);
    }
    if(overlay) {
        sources.emplace_back("initializationOptions");
    }
    std::vector<std::string> values;
    for(auto& setting: changed) {
        values.push_back(
            setting.origin.empty()
                ? std::format("{} = {}", setting.key, setting.value)
                : std::format("{} = {} ({})", setting.key, setting.value, setting.origin));
    }
    for(auto& rule: project.settings.compiled_rules) {
        values.push_back(std::format("the rule at {}", rule.origin));
    }
    LOG_INFO("Settings of the project at {}, from {}: {}",
             project.root,
             sources.empty() ? "the defaults alone" : llvm::join(sources, " and "),
             values.empty() ? "the defaults" : llvm::join(values, ", "));
}

/// Whether the project has its build to open before a document of it
/// opens: a database to index, one its rules name or one discovery finds,
/// or the index an earlier session built.
bool has_build(const Project& project) {
    // The rules of the user's file and the editor's apply to every folder,
    // one without C/C++ files among them: theirs count by a database they
    // name that is there.
    bool declared = ranges::any_of(project.settings.compiled_rules, [&](const CompiledRule& rule) {
        if(!rule.active_under(project.rules.configuration())) {
            return false;
        }
        if(rule.layer == SettingsLayer::User || rule.layer == SettingsLayer::Editor) {
            return ranges::any_of(rule.compile_commands, [](const Spelling& database) {
                return fs::exists(database.str());
            });
        }
        return rule.declares_sources();
    });
    if(declared || !discovered_databases(project.root).empty()) {
        return true;
    }
    auto store = CacheStore::open(path::join(project.settings.cache_dir, "cache"),
                                  cache_format_version,
                                  /*read_only=*/true);
    return store && index::database_exists(*store, project.database_key);
}

/// The cache of the files outside every folder, PCHs and PCMs included,
/// whatever the editor's settings name — theirs is the folders', and a
/// cache directory serves one project of a server: this server's own
/// directory under clice's temporary one, removed with the project
/// (make_project) — those of servers killed before, when the next one
/// makes its own. Why there is none: the temporary directory cannot be
/// used.
std::optional<std::string> use_temporary_cache(Settings& settings) {
    settings.cache_dir.clear();
    settings.cache_identity = {};
    settings.precompiled_dir.clear();
    auto temp = temp_root();
    if(!temp) {
        return std::move(temp.error());
    }
    remove_left_by_exited(*temp);
    CanonicalPath cache(Spelling::absolute(path::join(*temp, std::to_string(sys::pid()))));
    settings.cache_dir = cache.str();
    settings.precompiled_dir = path::join(cache.str(), "precompiled");
    settings.cache_identity = std::move(cache);
    return std::nullopt;
}

}  // namespace

void ServedProject::configure(const std::optional<codec::dyn::Value>& init_options,
                              llvm::ArrayRef<CanonicalPath> taken_cache_dirs) {
    auto shown = server.files.display(project.root);
    auto loaded = load_settings(project.root,
                                {
                                    .overlay = init_options,
                                    .configuration = server.requested_configuration,
                                    .strict = false,
                                    .taken_cache_dirs = taken_cache_dirs,
                                    .user_file = server.user_settings.path,
                                    .root_name = shown,
                                });
    project.settings = std::move(loaded.settings);
    configuration = std::move(loaded.configuration);
    settings_files = std::move(loaded.files);
    settings_issues = std::move(loaded.issues);
    log_settings(project, settings_files, loaded.changed, init_options.has_value());
    if(project.root.empty()) {
        if(auto error = use_temporary_cache(project.settings)) {
            refuse_cache(*error);
        }
    }
    if(!broken()) {
        project.background_index.set_manual_pause(project.settings.workers.indexing ==
                                                  IndexingMode::Manual);
    }

    // The files' problems are listed as their diagnostics, with one message;
    // the editor settings' are told each, the client showing a message once
    // however many projects find it.
    auto unserved = project.root.empty()
                        ? std::string("Nothing")
                        : std::format("Nothing under {}", project.file_table.display(project.root));
    const SettingsIssue* first = nullptr;
    std::size_t count = 0;
    for(auto& issue: settings_issues) {
        if(issue.file.empty()) {
            if(issue.severity == SettingsIssue::Severity::Warning) {
                LOG_GUIDANCE("{}", issue.message);
            } else {
                LOG_GUIDANCE("{}. {} is served until they are fixed and clice restarts",
                             issue.message,
                             unserved);
            }
            continue;
        }
        LOG_WARN("{}: {}", place(issue.file, issue), issue.message);
        if(!first || (first->severity != issue.severity &&
                      issue.severity == SettingsIssue::Severity::Error)) {
            first = &issue;
        }
        count += 1;
    }
    if(first) {
        LOG_GUIDANCE(
            "Configuration problem in {}: {}{}{}",
            place(project.file_table.display_identity(first->file), *first),
            first->message,
            count == 1 ? std::string()
                       : std::format(" (and {} more, listed as the files' problems)", count - 1),
            first->severity == SettingsIssue::Severity::Error
                ? std::format(". {} is served until it is fixed and clice restarts", unserved)
                : std::string());
    }
}

llvm::StringRef ServedProject::settings_file() const {
    auto own = ranges::find_if(settings_files, [](const SettingsFile& file) {
        return file.layer == SettingsLayer::Project || file.layer == SettingsLayer::Local;
    });
    return own == settings_files.end() ? llvm::StringRef() : llvm::StringRef(own->path);
}

void ServedProject::start() {
    if(!broken()) {
        project.use_configuration(configuration);
        if(!project.root.empty() && documents.empty() && !has_build(project)) {
            waiting = true;
            return;
        }
    }
    open();
}

void ServedProject::open() {
    waiting = false;
    server.log_into(*this);
    if(!broken() && project.root.empty()) {
        auto opened = project.open({
            .configuration = configuration,
            .load = Project::OpenOptions::Load::Rules,
            .cache = Project::OpenOptions::Cache::Build,
        });
        if(!opened.unwritable.empty()) {
            refuse_cache(opened.unwritable);
        }
    } else if(!broken()) {
        llvm::SmallVector<CanonicalPath> open_files;
        for(auto& [path_id, document]: documents) {
            open_files.emplace_back(project.file_table.resolve(path_id));
        }
        // LIMITATION: the load runs on the event loop, so the server answers
        // nothing while it runs, not even what the master alone answers
        // (`#include` completion), and a large project added while running (a
        // new workspace folder, a file of another project) stalls every
        // project for its load.
        auto opened = project.open({
            .configuration = configuration,
            .cache = Project::OpenOptions::Cache::Write,
            .files = std::move(open_files),
        });
        if(!opened.unwritable.empty()) {
            refuse_cache(opened.unwritable);
            serve();
            return;
        }
        // Rules keeping every unit out of the background index leave the
        // index as saved: no indexer refreshes what it withholds.
        project.freshness.options.withhold = project.rules.indexes_any();
        commands_missing =
            ranges::none_of(opened.members, [&](Fid member) { return project.declared(member); }) &&
            !project.rules.declares_sources() && !project.found_unreadable_database();
        // What the load read the databases and the saved index with.
        server.return_freed_memory();
        if(project.index_waits) {
            // The documents wait for their compiles until the initial
            // handover wait resolves to writer or read-only mode.
            readiness = Readiness::Opening;
            loaded.reset();
            opening_task.spawn(open_index_task());
            return;
        }
    }
    serve();
}

namespace {

chrono::milliseconds writer_poll_interval() {
    return chrono::milliseconds(env_integer("CLICE_TEST_WRITER_POLL_MS").value_or(2'000));
}

}  // namespace

void ServedProject::start_writer_services() {
    if(project.database && !project.database->read_only()) {
        start_control_listener();
    }
    project.background_index.start({.skipped_diagnostics = !project.rules.parses_every_body()});
    bg_tasks.spawn(checkpoint_task());
    if(project.choices.dirty || project.precompiled_dirty) {
        schedule_metadata_flush();
    }
}

void ServedProject::serve() {
    bool was_opening = readiness == Readiness::Opening;
    started = true;
    if(readiness == Readiness::Stopping || server.shutting_down()) {
        readiness = Readiness::Stopping;
        loaded.set();
        return;
    }
    if(broken()) {
        readiness = Readiness::Failed;
        loaded.set();
        return;
    }
    readiness = Readiness::Ready;
    if(project.writer_lock) {
        start_writer_services();
    } else if(project.root.empty()) {
        project.background_index.start({.skipped_diagnostics = !project.rules.parses_every_body()});
    }
    server.load_choices(*this);

    // Documents adopted before the project started — held while its root's
    // previous project shut down — have it decided now whether they
    // compile, after the load: divergence detection sees the persisted
    // shards it just loaded (a restored unsaved buffer must compile, not
    // read as merely unindexed).
    bool recorded = false;
    for(auto& [path_id, document]: documents) {
        recorded = project.record_provisional(path_id) || recorded;
    }
    if(recorded) {
        commands_changed({});
        schedule_metadata_flush();
    }
    for(auto& [path_id, document]: documents) {
        project.background_index.index_related_first(path_id);
        book_skipped_diagnostics(path_id, true);
        decide_compiling(path_id);
    }
    loaded.set();
    if(was_opening && !documents.empty() && server.client) {
        server.client->refresh_diagnostics();
        server.client->refresh();
    }

    if(project.root.empty()) {
        return;
    }
    auto poll_seconds = chrono::seconds(project.settings.poll_seconds);
    project.file_table.disk.add_root(project.root, {.max = poll_seconds});
    // Watched from the project load on: each database is baselined at the
    // read its entries came from.
    project.watch_databases();
    for(auto& [path_id, document]: documents) {
        discover_around(path_id);
    }
    server.watch_settings();
    if(poll_seconds.count() > 0) {
        bg_tasks.spawn(sources_poll_task());
        server.polling_files = true;
    }
    if(!project.writer_lock) {
        next_writer_poll = chrono::steady_clock::now() + writer_poll_interval();
    }
}

async::task<> ServedProject::open_index_task() {
    auto lock = co_await project.wait_for_writer();
    if(server.shutting_down() || readiness == Readiness::Stopping) {
        readiness = Readiness::Stopping;
        project.index_waits = false;
        loaded.set();
        co_return;
    }
    if(lock) {
        Project::Opened opened;
        auto commands = project.open_index(std::move(*lock), opened);
        if(opened.unwritable.empty()) {
            if(!commands.empty()) {
                commands_changed(std::move(commands), /*from_snapshot=*/true);
            }
        } else {
            refuse_cache(opened.unwritable);
        }
    } else if(lock.error() == index::WriterLock::Refused::Unopenable) {
        project.index_waits = false;
        refuse_cache(std::format(
            "Cannot open the index writer lock under {}; give clice write access to it, or set "
            "`cache_dir` in clice.toml to a directory it can write",
            std::string_view(project.settings.cache_dir)));
    } else {
        Project::Opened opened;
        project.open_without_index(opened);
        if(!opened.unwritable.empty()) {
            refuse_cache(opened.unwritable);
        } else {
            auto holder = index::WriterLock::holder(project.settings.cache_dir);
            LOG_GUIDANCE(
                "Another clice process{} holds the index in {}: serving open files under {} "
                "without workspace indexing (full indexing resumes automatically once it exits)",
                holder.empty() ? "" : std::format(" ({})", holder),
                std::string_view(project.settings.cache_dir),
                project.file_table.display(project.root));
        }
    }
    serve();
}

void ServedProject::refresh_open_documents(bool force_refresh) {
    bool refresh = force_refresh;
    llvm::SmallVector<Fid> changed;
    for(auto& [path_id, document]: documents) {
        if(!document.compiles && !query().serving(path_id)) {
            start_compiling(path_id);
            if(document.compiles) {
                refresh = true;
            }
            changed.push_back(path_id);
        } else if(!index_current(path_id)) {
            changed.push_back(path_id);
        }
        if(merge_again(path_id)) {
            refresh = true;
        }
    }
    auto* client = server.client;
    if(!client) {
        return;
    }
    if(refresh) {
        client->refresh_diagnostics();
        client->refresh();
    } else if(!changed.empty()) {
        client->index_changed(changed);
    }
}

void ServedProject::poll_writer_lock() {
    if(broken() || readiness != Readiness::Ready || server.shutting_down() || project.writer_lock ||
       !project.store || !project.precompiled_store || project.root.empty() || !started) {
        return;
    }
    auto now = chrono::steady_clock::now();
    if(now < next_writer_poll) {
        return;
    }
    next_writer_poll = now + writer_poll_interval();
    project.forget_evicted_pchs();
    if(auto lock = index::WriterLock::acquire(project.settings.cache_dir)) {
        promote_to_writer(std::move(*lock));
    }
}

void ServedProject::promote_to_writer(index::WriterLock lock) {
    if(broken() || readiness != Readiness::Ready || server.shutting_down() || !project.store) {
        return;
    }
    Project::Opened opened;
    auto commands = project.open_index(std::move(lock), opened);
    if(!opened.unwritable.empty()) {
        refuse_cache(opened.unwritable);
        if(auto* client = server.client) {
            for(auto& [path_id, document]: documents) {
                client->retract(path_id);
            }
        }
        return;
    }
    if(!opened.promotion_failed.empty()) {
        if(!commands.empty()) {
            project.watch_databases();
            commands_changed(std::move(commands), /*from_snapshot=*/true);
        }
        LOG_WARN("Failed to promote {} to index writer ({}); retrying later",
                 project.file_table.display(project.root),
                 opened.promotion_failed);
        next_writer_poll = chrono::steady_clock::now() + writer_poll_interval() * 2;
        return;
    }
    LOG_INFO(
        "Acquired the index writer lock for {}; background indexing and index persistence are now "
        "active",
        project.file_table.display(project.root));
    project.watch_databases();
    auto current_choice = [&](Fid id) -> std::optional<ContextChoice> {
        auto* active = active_choice(id);
        return active ? std::optional(*active) : std::nullopt;
    };
    llvm::SmallVector<std::pair<Fid, std::optional<ContextChoice>>> before_choices;
    for(auto& [path_id, document]: documents) {
        before_choices.emplace_back(path_id, current_choice(path_id));
    }
    server.reload_choices(*this);
    for(auto& [path_id, before]: before_choices) {
        if(before != current_choice(path_id)) {
            choice_changed(*server.find_session(path_id));
        }
    }
    server.update_owners_later();
    if(!commands.empty()) {
        commands_changed(std::move(commands), /*from_snapshot=*/true);
    } else {
        recheck_open_commands();
    }
    start_writer_services();
    for(auto& [path_id, document]: documents) {
        project.background_index.index_related_first(path_id);
        book_skipped_diagnostics(path_id, true);
    }
    refresh_open_documents(/*force_refresh=*/true);
    if(auto* client = server.client) {
        client->report_indexing_state();
    }
    server.hooks.happened(LoopEvent::WriterPromoted);
}

bool ServedProject::ready_to_compile() const {
    return !broken() && readiness == Readiness::Ready && !server.shutting_down() &&
           project.precompiled_store.has_value();
}

void ServedProject::refuse_cache(llvm::StringRef why) {
    readiness = Readiness::Failed;
    loaded.set();
    LOG_GUIDANCE("{}. Until clice restarts, {} is served",
                 why,
                 project.root.empty()
                     ? std::string("no file outside every workspace folder")
                     : std::format("nothing under {}", project.file_table.display(project.root)));
}

async::task<> ServedProject::stop_writer_watch() {
    readiness = Readiness::Stopping;
    loaded.set();
    if(std::exchange(opening_stopping, true)) {
        co_await opening_stopped.wait();
        co_return;
    }
    opening_task.cancel();
    co_await opening_task.join();
    project.index_waits = false;
    opening_stopped.set();
}

async::task<> ServedProject::shutdown() {
    co_await stop_writer_watch();
    if(endpoint_recorded) {
        index::remove_endpoint(project.settings.cache_dir);
        endpoint_recorded = false;
    }
#ifndef _WIN32
    if(!control_socket.empty()) {
        fs::remove(control_socket);
    }
#endif
    bg_tasks.cancel();
    co_await bg_tasks.join();
    // Quiesce in-flight compilation and indexing first so the persisted
    // snapshot below covers everything that actually completed.
    co_await stop_compiles();
    // Requests have unwound and released their interest; the shared tail
    // stops the background index and winds down the graph's attempts before
    // the persistence pass.
    co_await project.shutdown();
}

ServedDocument* ServedProject::find_document(Fid path_id) {
    auto it = documents.find(path_id);
    return it != documents.end() ? &it->second : nullptr;
}

const ServedDocument* ServedProject::find_document(Fid path_id) const {
    auto it = documents.find(path_id);
    return it != documents.end() ? &it->second : nullptr;
}

bool ServedProject::owns(const Session& session) const {
    auto* document = server.find_document(session.path_id);
    return document && document->session.get() == &session && document->owner == this;
}

std::shared_ptr<const DocumentCompile> ServedProject::latest(Fid path_id) const {
    auto* document = find_document(path_id);
    return document ? document->latest : nullptr;
}

std::shared_ptr<const DocumentCompile> ServedProject::latest_at(const Session& session) const {
    auto compiled = latest(session.path_id);
    if(!compiled || !compiled->output) {
        return nullptr;
    }
    auto& output = *compiled->output;
    return output.version == session.version && output.source->hash() == session.source->hash()
               ? compiled
               : nullptr;
}

bool ServedProject::current(Fid path_id) const {
    auto compiled = latest(path_id);
    return compiled && compiled->generation &&
           *compiled->generation == project.graph.generation(ast_node(path_id));
}

bool ServedProject::index_current(Fid path_id) const {
    auto compiled = latest(path_id);
    return current(path_id) && compiled->index && compiled->index->loaded();
}

void ServedProject::update_latest(Fid path_id, llvm::function_ref<void(DocumentCompile&)> edit) {
    auto& document = *find_document(path_id);
    auto next = document.latest ? DocumentCompile(*document.latest) : DocumentCompile();
    edit(next);
    document.latest = std::make_shared<const DocumentCompile>(std::move(next));
}

void ServedProject::adopt(Fid path_id) {
    // Every invalidation from now on counts in the generation its compiles
    // and its requests' PCH adoptions read, before its first compile too.
    project.graph.add(ast_node(path_id));
    documents[path_id] = {};
    if(readonly(path_id) == ReadonlyMode::Off || !server.shows_other_contexts(path_id)) {
        start_compiling(path_id);
    }
    // What the disk holds under the buffer: a later save or outside
    // write is then a change from it, even for a file nothing else knew.
    project.file_table.disk.current(path_id);
    // Its first document opens a project start() left waiting, and goes
    // with the documents open() takes.
    bool opening = waiting;
    if(opening) {
        open();
    }
    // A database generated since the start counts: the poll, or the
    // discovery around this file, has loaded it by now. A provisional
    // member's command is a guess too.
    if(std::exchange(commands_missing, false) &&
       ranges::none_of(project.members(), [&](Fid member) { return project.declared(member); }) &&
       !project.found_unreadable_database()) {
        auto why = project.why_no_members(project.file_table.display(project.root));
        why.front() = llvm::toUpper(why.front());
        LOG_GUIDANCE(
            "{} Compile commands will be guessed; see "
            "https://docs.clice.io/clice/guide/quick-start#project-setup for setup.",
            why);
    }
    if(opening || !started || broken()) {
        return;
    }
    if(project.record_provisional(path_id)) {
        commands_changed({});
        schedule_metadata_flush();
    }
    server.recheck_choice(path_id);
    project.background_index.index_related_first(path_id);
    book_skipped_diagnostics(path_id, true);
    decide_compiling(path_id);
}

void ServedProject::decide_compiling(Fid path_id) {
    // A compiled document needs no decision: builds stay pull-driven.
    if(find_document(path_id)->compiles) {
        return;
    }
    auto& session = *server.find_session(path_id);
    auto& background = project.background_index;
    if(auto* shard = project.index.shard(path_id)) {
        // A buffer that already diverges from the indexed content (a
        // restored unsaved file) can never be served read-only: it compiles
        // now instead of answering empty until the first edit.
        if(!shard->matches_content(*session.source)) {
            start_compiling(path_id);
        }
        return;
    }
    // Nothing indexed yet: reading this file is the reason to index it
    // first — unless the background index cannot run passes now (not started
    // yet, or paused/leased) or the file is no unit of the build (a header,
    // which only the units reading it index), in which case no shard will
    // arrive soon and only an AST can serve a readonly="auto" document.
    // Still queue at the front when started so resuming indexes it first.
    if(background.pass_allowed() && project.is_unit(path_id)) {
        background.index_first(path_id);
    } else {
        if(background.started() && project.is_unit(path_id)) {
            background.index_first(path_id);
        }
        start_compiling(path_id);
    }
}

bool ServedProject::look_for_database(bool force) {
    if(!waiting || server.shutting_down()) {
        return false;
    }
    if(!force) {
        auto poll = chrono::seconds(project.settings.poll_seconds);
        auto now = chrono::steady_clock::now();
        if(poll.count() == 0 || now < next_look) {
            return false;
        }
        next_look = now + poll;
    }
    if(!has_build(project)) {
        return false;
    }
    open();
    server.update_owners_later();
    return true;
}

void ServedProject::release(Fid path_id) {
    auto path = project.file_table.resolve(path_id);
    server.pool.forget_document(path_id.raw);
    project.graph.invalidate(ast_node(path_id));
    project.buffer_scans.forget(path_id);
    documents.erase(path_id);
    server.return_freed_memory();
    LOG_DEBUG("Released {}", path);
}

void ServedProject::record_saved(Fid path_id) {
    if(broken()) {
        return;
    }
    // LIMITATION: the editor's compile indexes the buffer for the reads of
    // this session alone, never for the project's index: each save of an
    // open source also compiles it in the background, in full.
    //
    // The open files the save made stale show what their background run
    // finds as soon as it can (show_skipped_diagnostics).
    if(!project.rules.parses_every_body()) {
        auto& background = project.background_index;
        for(auto& [open, document]: documents) {
            if(background.queue().queued(open)) {
                background.index_first(open);
            }
        }
    }
    if(project.record_provisional(path_id)) {
        commands_changed({});
        schedule_metadata_flush();
    }
}

void ServedProject::schedule_metadata_flush() {
    if(metadata_flush_scheduled || server.shutting_down() || project.root.empty() ||
       !project.writer_lock) {
        return;
    }
    metadata_flush_scheduled = true;
    bg_tasks.spawn(metadata_flush_task());
}

async::task<> ServedProject::metadata_flush_task() {
    // One loop turn of debounce coalesces a burst of marks into one save;
    // the save itself batches whatever else is dirty by then. Marks
    // arriving while the save runs schedule one again, and
    // a save that could not clear the flags (serialization or write
    // failure) retries on the next spawn with this backoff.
    // Time is the feature: the debounce.
    co_await async::sleep(chrono::milliseconds(50));
    metadata_flush_scheduled = false;
    co_await project.save();
    if(project.precompiled_dirty || project.choices.dirty) {
        // Time is the feature: the retry's backoff.
        co_await async::sleep(chrono::seconds(5));
        schedule_metadata_flush();
    }
}

async::task<> ServedProject::checkpoint_task() {
    // What the saves the database refuses may leave in memory before the
    // background index waits for one to commit.
    constexpr std::uint64_t unsaved_limit = 256ull << 20;
    std::optional<ScopedPause> waiting;
    while(true) {
        // Time is the feature: the checkpoints' pace.
        co_await async::sleep(checkpoint_interval());
        co_await project.checkpoint();
        if(project.index.last_save_shards() > 0) {
            server.hooks.happened(LoopEvent::Checkpoint);
        }
        if(project.unsaved_bytes <= unsaved_limit) {
            waiting.reset();
        } else if(!waiting) {
            LOG_GUIDANCE(
                "Background indexing waits until the index can be saved under {}: {} of "
                "it are unsaved",
                std::string_view(project.settings.cache_dir),
                format_bytes(project.unsaved_bytes));
            waiting.emplace(project.background_index);
        }
    }
}

void ServedProject::start_control_listener() {
    auto& cache_dir = project.settings.cache_dir;
    auto listener = control::listen(cache_dir, server.loop);
    if(!listener) {
        LOG_WARN("Failed to start the control channel, so `clice index` cannot ask this server: {}",
                 listener.error());
        return;
    }
    if(!index::write_endpoint(cache_dir,
                              {.pid = static_cast<std::uint32_t>(sys::pid()),
                               .version = std::string(clice::version),
                               .socket = listener->name})) {
        return;
    }
    endpoint_recorded = true;
    LOG_INFO("Control channel listening on {}", listener->name);
    control_socket = std::move(listener->name);
    bg_tasks.spawn(control::serve(*this, std::move(listener->acceptor)));
}

async::task<> ServedProject::sources_poll_task() {
    // LIMITATION: clice registers no workspace/didChangeWatchedFiles: a file
    // changed outside the editor (a git checkout, a generator) is seen at the
    // polls' pace (up to 30 s), unless a check reads it first; a change to
    // clice.toml when the editor saves it.
    auto interval = chrono::seconds(project.settings.poll_seconds);
    while(true) {
        // Time is the feature: the workspace loop's pace.
        co_await async::sleep(interval);
        co_await poll_sources();
        auto affected = project.ask_compilers_again(open_files());
        if(!affected) {
            continue;
        }
        // One whose first compile is still in flight may have resolved its
        // command before the answer.
        for(auto& [path_id, document]: documents) {
            auto& latest = document.latest;
            if((!latest ||
                (latest->output && !latest->output->diagnostics.query_failure.empty())) &&
               !ranges::contains(affected->stale, path_id)) {
                affected->stale.push_back(path_id);
            }
        }
        follow(*affected);
        server.hooks.happened(LoopEvent::CompilersAnswered);
    }
}

CommandRequest ServedProject::command_request(Fid path_id, const ContextChoice* candidate) const {
    SpellingID preferred;
    if(auto shown = project.file_table.shown_as(path_id)) {
        preferred = project.file_table.find_spelling(Spelling::absolute(*shown));
    }
    return {
        .choice = candidate ? candidate : active_choice(path_id),
        .open = true,
        .preferred_spelling = preferred,
    };
}

const ContextChoice* ServedProject::active_choice(Fid path_id) const {
    auto* entry = server.choice(path_id);
    return entry && entry->project == this && entry->active ? &entry->choice : nullptr;
}

Fid ServedProject::host_of(Fid path_id) {
    if(auto* choice = active_choice(path_id); choice && choice->host.valid()) {
        return choice->host;
    }
    return project.host_of(path_id);
}

const clang::LangOptions& ServedProject::dialect(Fid path_id) {
    return project.dialect(path_id, active_choice(path_id));
}

}  // namespace clice
