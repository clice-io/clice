module clice;

import :index.database;
import :index.database.writer_lock;
import :project.discovery;
import :project.project;
import :settings.settings;
import :support.text;
import :unittests.utils.cdb_helper;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.file_table;
import :vfs.path;

namespace clice::testing {
namespace {

ZEST_SUITE(ProjectOpen) {

/// A project of one unit including a header, its database at the root.
TempDir tmp;
CanonicalPath root{Spelling::absolute(tmp.root)};
FileTable files;
Project project{files};

ProjectOpenTEST() {
    tmp.touch("main.cpp", "#include \"util.h\"\nint main() { return util(); }\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {.dir = tmp.root, .file = tmp.path("main.cpp")}
    }));
}

/// Open `into` at the root under its settings, as `options` say.
Project::Opened open(Project& into, Project::OpenOptions options) {
    auto loaded = load_settings(root);
    ZASSERT(!loaded.broken());
    into.root = root;
    into.settings = std::move(loaded.settings);
    options.configuration = loaded.configuration;
    return into.open(options);
}

Fid fid(llvm::StringRef relative) {
    return files.intern(Spelling::absolute(tmp.path(relative)));
}

ZEST_CASE(RulesWithoutDatabases) {
    tmp.touch("clice.toml", R"(
default_configuration = "debug"

[[rules]]
configuration = "debug"
append = ["-DDEBUG"]
)");
    auto opened = open(project, {.load = Project::OpenOptions::Load::Rules});
    ZEXPECT(project.rules.configuration() == "debug");
    ZEXPECT(project.cdb.source_count() == 0U);
    ZEXPECT(opened.members.empty());
}

ZEST_CASE(DatabasesWithoutGraph) {
    auto opened = open(project, {.load = Project::OpenOptions::Load::Databases});
    ZEXPECT(project.cdb.source_count() == 1U);
    ZEXPECT(!project.entries(fid("main.cpp")).empty());
    ZEXPECT(opened.members.empty());
    ZEXPECT(!project.dep_graph.knows(fid("util.h")));
}

ZEST_CASE(MembersScanGraph) {
    auto opened = open(project, {});
    ZEXPECT(opened.members.size() == 1U);
    ZEXPECT(project.dep_graph.knows(fid("util.h")));
}

ZEST_CASE(DatabaseAboveFile) {
    // Below the root's direct subdirectories, discovery finds a database
    // only above the file a run is about.
    tmp.touch("deep/er/tool.cpp", "int tool() { return 1; }\n");
    tmp.touch("deep/er/compile_commands.json",
              build_cdb_json({
                  {.dir = tmp.root, .file = tmp.path("deep/er/tool.cpp")}
    }));
    open(project,
         {
             .load = Project::OpenOptions::Load::Databases,
             .files = {CanonicalPath(Spelling::absolute(tmp.path("deep/er/tool.cpp")))},
         });
    ZEXPECT(project.cdb.source_count() == 2U);
    ZEXPECT(!project.entries(fid("deep/er/tool.cpp")).empty());
}

ZEST_CASE(ReaderWithoutIndex) {
    auto opened = open(project,
                       {
                           .cache = Project::OpenOptions::Cache::Read,
                       });
    ZEXPECT(llvm::StringRef(opened.unreadable).starts_with("No index cache at"));
    ZEXPECT(!project.store.has_value());
    ZEXPECT(project.database == nullptr);
    // A reader creates nothing in the cache directory.
    ZEXPECT(!fs::exists(tmp.path(".clice")));
}

ZEST_CASE(WriterThenReader) {
    auto written = open(project,
                        {
                            .cache = Project::OpenOptions::Cache::Write,
                        });
    ZEXPECT(written.unreadable.empty());
    ZASSERT(project.database != nullptr);
    ZEXPECT(!project.database->read_only());
    ZEXPECT(project.writer_lock.has_value());

    // Beside the writer, a reader opens the database read-only, without
    // the lock; an index with no units yet reads as empty with the build.
    FileTable reader_files;
    Project reader{reader_files};
    auto read = open(reader,
                     {
                         .cache = Project::OpenOptions::Cache::Read,
                     });
    ZEXPECT(read.unreadable.empty());
    ZASSERT(reader.database != nullptr);
    ZEXPECT(reader.database->read_only());
    ZEXPECT(!reader.writer_lock.has_value());
}

ZEST_CASE(SecondWriterWaits) {
    // A writer finding the lock held leaves its index closed, taking no
    // build's entries, until the lock comes free: then it opens it as the
    // writer.
    open(project, {.cache = Project::OpenOptions::Cache::Write});
    ZASSERT(project.writer_lock.has_value());

    FileTable second_files;
    Project second{second_files};
    open(second, {.cache = Project::OpenOptions::Cache::Write});
    ZEXPECT(second.index_waits);
    ZEXPECT(second.database == nullptr);

    project.database.reset();
    project.writer_lock.reset();
    auto lock = index::WriterLock::acquire(second.settings.cache_dir);
    ZASSERT(lock.has_value());
    Project::Opened opened;
    second.open_index(std::move(*lock), opened);
    ZEXPECT(!second.index_waits);
    ZEXPECT(opened.unwritable.empty());
    ZASSERT(second.database != nullptr);
    ZEXPECT(!second.database->read_only());
    ZEXPECT(second.writer_lock.has_value());
}

ZEST_CASE(ReadOnlyAndPromote) {
    // A second writer finding the lock held opens in read-only mode with a
    // private temporary precompiled store; session context choice edits
    // survive promotion and private precompiled records are never marked for
    // persistence over the shared database.
    open(project, {.cache = Project::OpenOptions::Cache::Write});
    ZASSERT(project.writer_lock.has_value());
    ZASSERT(project.database != nullptr);
    ContextChoice saved_choice{.host = fid("main.cpp")};
    project.save_choices({
        {fid("util.h"), &saved_choice}
    });
    ZASSERT(project.database->write(
        {
            {.kind = index::BlobKind::ContextChoices,
             .key = "contexts",
             .bytes = copy_bytes(project.choices.bytes)                                   },
            {.kind = index::BlobKind::PrecompiledRecords,
             .key = "artifacts",
             .bytes = copy_bytes(R"({"paths":[],"pch_index_format":0,"pch":[],"pcm":[]})")},
    },
        {}));
    // Close the first LMDB handle in this process while keeping writer_lock held.
    project.database.reset();

    std::string private_dir;
    {
        FileTable second_files;
        Project second{second_files};
        open(second, {.cache = Project::OpenOptions::Cache::Write});
        ZEXPECT(second.index_waits);
        ZEXPECT(!second.precompiled_store.has_value());
        ZEXPECT(second.database == nullptr);

        Project::Opened opened;
        second.open_read_only(opened);
        ZEXPECT(!second.index_waits);
        ZEXPECT(opened.unwritable.empty());
        ZEXPECT(!second.private_precompiled_dir.empty());
        private_dir = second.private_precompiled_dir;
        ZEXPECT(fs::is_directory(private_dir));
        ZASSERT(second.precompiled_store.has_value());
        ZASSERT(second.database != nullptr);
        ZEXPECT(second.database->read_only());
        ZEXPECT(!second.writer_lock.has_value());
        ZEXPECT(!second.saved_choices().empty());

        // Reset choices in-session: promotion must not resurrect the old disk entry.
        second.save_choices({});
        ZEXPECT(second.choices.modified);
        ZEXPECT(second.choices.dirty);

        // Private precompiled products must not dirty the shared PrecompiledRecords blob.
        second.mark_precompiled_dirty();
        ZEXPECT(!second.precompiled_dirty);

        // Release first writer lock and promote second to writer.
        project.writer_lock.reset();
        auto lock = index::WriterLock::acquire(second.settings.cache_dir);
        ZASSERT(lock.has_value());
        Project::Opened promoted;
        second.open_index(std::move(*lock), promoted);
        ZEXPECT(promoted.unwritable.empty());
        ZASSERT(second.database != nullptr);
        ZEXPECT(!second.database->read_only());
        ZEXPECT(second.writer_lock.has_value());
        ZEXPECT(second.private_precompiled_dir == private_dir);
        ZEXPECT(second.choices.modified);
        ZEXPECT(second.choices.dirty);
        ZEXPECT(second.saved_choices().empty());
        ZEXPECT(!second.precompiled_dirty);
        // Existing shared PrecompiledRecords blob in index.mdb stays untouched.
        ZEXPECT(second.database->contains(index::BlobKind::PrecompiledRecords, "artifacts"));
    }
    // Destruction removes the private temporary precompiled store directory.
    ZEXPECT(!fs::exists(private_dir));
}

ZEST_CASE(ReadOnlyWithoutDatabase) {
    // When another process holds the writer lock before any index.mdb exists,
    // read-only open succeeds with no database and a private precompiled store.
    auto loaded = load_settings(root);
    ZASSERT(!loaded.broken());
    ZASSERT(fs::create_directories(loaded.settings.cache_dir));
    auto held = index::WriterLock::acquire(loaded.settings.cache_dir);
    ZASSERT(held.has_value());

    FileTable second_files;
    Project second{second_files};
    open(second, {.cache = Project::OpenOptions::Cache::Write});
    ZEXPECT(second.index_waits);

    Project::Opened opened;
    second.open_read_only(opened);
    ZEXPECT(!second.index_waits);
    ZEXPECT(opened.unwritable.empty());
    ZEXPECT(second.database == nullptr);
    ZEXPECT(second.precompiled_store.has_value());
    ZEXPECT(!second.private_precompiled_dir.empty());
    ZEXPECT(!second.refresh_read_only().has_value());
}

ZEST_CASE(PromotionClearsRemovedChoices) {
    // If the writer discards or clears ContextChoices while a second server
    // is read-only without local choice edits, promotion clears stale cached
    // choice bytes rather than resurrecting them.
    open(project, {.cache = Project::OpenOptions::Cache::Write});
    ZASSERT(project.writer_lock.has_value());
    ZASSERT(project.database != nullptr);
    ContextChoice saved_choice{.host = fid("main.cpp")};
    project.save_choices({
        {fid("util.h"), &saved_choice}
    });
    ZASSERT(project.database->write(
        {
            {.kind = index::BlobKind::ContextChoices,
             .key = "contexts",
             .bytes = copy_bytes(project.choices.bytes)},
    },
        {}));
    project.database.reset();

    FileTable second_files;
    Project second{second_files};
    open(second, {.cache = Project::OpenOptions::Cache::Write});
    Project::Opened ro;
    second.open_read_only(ro);
    ZEXPECT(!second.saved_choices().empty());
    // Close second's handle briefly while simulating writer removing the blob.
    second.index.clear();
    second.database.reset();

    {
        auto db = index::open_database(*project.store, project.database_key);
        ZASSERT(db.has_value());
        ZASSERT((*db)->write(
            {
        },
            {{index::BlobKind::ContextChoices, "contexts"}}));
    }
    project.writer_lock.reset();
    auto lock = index::WriterLock::acquire(second.settings.cache_dir);
    ZASSERT(lock.has_value());
    Project::Opened promoted;
    second.open_index(std::move(*lock), promoted);
    ZEXPECT(promoted.unwritable.empty());
    ZEXPECT(second.saved_choices().empty());
}

};  // ZEST_SUITE(ProjectOpen)

}  // namespace
}  // namespace clice::testing
