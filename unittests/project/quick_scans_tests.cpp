module clice;

import :index.database.writer_lock;
import :project.quick_scans;
import :project.project;
import :settings.settings;
import :support.text;
import :unittests.utils.cdb_helper;
import :unittests.utils.forwarding_database;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.path;

namespace clice::testing {
namespace {

struct ProjectSession {
    ProjectSession(const CanonicalPath& root,
                   Project::OpenOptions::Cache cache,
                   llvm::StringRef cache_dir = {}) : project(files, root, &loop, nullptr) {
        auto loaded = load_settings(root);
        ZASSERT(!loaded.broken());
        project.settings = std::move(loaded.settings);
        if(!cache_dir.empty()) {
            project.settings.cache_dir = cache_dir;
        }
        opened = project.open({
            .configuration = loaded.configuration,
            .cache = cache,
        });
        ZASSERT(opened.unwritable.empty());
        ZASSERT(opened.unreadable.empty());
    }

    ~ProjectSession() {
        close();
    }

    Fid fid(llvm::StringRef path) {
        return files.intern(Spelling::absolute(path));
    }

    void save() {
        loop.schedule(project.save());
        loop.run();
    }

    void close() {
        if(!std::exchange(closed, true)) {
            loop.schedule(project.shutdown());
            loop.run();
            project.database.reset();
            project.writer_lock.reset();
        }
    }

    async::event_loop loop;
    FileTable files;
    Project project;
    Project::Opened opened;
    bool closed = false;
};

ZEST_SUITE(SavedQuickScans) {

ZEST_CASE(CodecRoundTrip) {
    auto scan = std::make_shared<ScanResult>();
    scan->module_name = "example";
    scan->is_interface_unit = true;
    scan->in_global_fragment = true;
    scan->need_preprocess = true;
    scan->utf8 = false;
    scan->has_import = true;
    scan->directives_hash = 0x1122334455667788;
    scan->includes.push_back({
        .path = "dir/header.h",
        .offset = 11,
        .name_offset = 22,
        .name_length = 33,
        .conditional = true,
        .conditional_depth = 4,
        .is_angled = true,
        .is_include_next = true,
    });
    QuickScanRecord record{
        .stamp =
            {
                    .size = 12345,
                    .mtime_ns = 123456789,
                    .ctime_ns = 234567891,
                    .id =
                    {
                        .device = 42,
                        .file = 43,
                        .file_high = 44,
                    }, },
        .content_hash = 0x8877665544332211,
        .scan = std::move(scan),
    };

    auto bytes = encode_quick_scan(record);
    auto decoded = decode_quick_scan(as_chars(bytes));
    ZASSERT(decoded);
    ZEXPECT(decoded->stamp == record.stamp);
    ZEXPECT(decoded->content_hash == record.content_hash);

    auto& actual = *decoded->scan;
    ZEXPECT(actual.module_name == "example");
    ZEXPECT(actual.is_interface_unit);
    ZEXPECT(actual.in_global_fragment);
    ZEXPECT(actual.need_preprocess);
    ZEXPECT(!actual.utf8);
    ZEXPECT(actual.has_import);
    ZEXPECT(actual.directives_hash == record.scan->directives_hash);
    ZASSERT(actual.includes.size() == 1);
    auto& include = actual.includes.front();
    ZEXPECT(include.path == "dir/header.h");
    ZEXPECT(include.offset == 11);
    ZEXPECT(include.name_offset == 22);
    ZEXPECT(include.name_length == 33);
    ZEXPECT(include.conditional);
    ZEXPECT(include.conditional_depth == 4);
    ZEXPECT(include.is_angled);
    ZEXPECT(include.is_include_next);
    ZEXPECT(actual.modules.empty());
    ZEXPECT(actual.import_offsets.empty());
    ZEXPECT(actual.deps.empty());

    bytes.pop_back();
    ZEXPECT(!decode_quick_scan(as_chars(bytes)));
}

ZEST_CASE(HeaderChecked) {
    auto bytes = encode_quick_scan_header();
    ZEXPECT(valid_quick_scan_header(as_chars(bytes)));
    ZEXPECT(!valid_quick_scan_header({}));
    bytes.pop_back();
    ZEXPECT(!valid_quick_scan_header(as_chars(bytes)));
}

ZEST_CASE(RestartUsesReliableScans) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\nint main() { return util(); }\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {.dir = tmp.root, .file = tmp.path("main.cpp")}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));

    auto open = [&](std::size_t hits) {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.total_files == 2);
        ZEXPECT(session.opened.scan.scan_cache_hits == hits);
    };

    open(0);
    open(2);

    tmp.touch("util.h", "inline int util() { return 0; }\n");
    age_file(tmp.path("util.h"));
    open(1);
    open(2);
}

ZEST_CASE(SearchConfigChangesResolveAgain) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include <choice.h>\n");
    tmp.touch("one/choice.h", "constexpr int choice = 1;\n");
    tmp.touch("two/choice.h", "constexpr int choice = 2;\n");
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("one/choice.h"));
    age_file(tmp.path("two/choice.h"));
    auto write_cdb = [&](bool reversed) {
        auto first = reversed ? tmp.path("two") : tmp.path("one");
        auto second = reversed ? tmp.path("one") : tmp.path("two");
        tmp.touch("compile_commands.json",
                  build_cdb_json({
                      {tmp.root, tmp.path("main.cpp"), {"-I", first, "-I", second}}
        }));
    };
    write_cdb(false);
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        auto main = session.fid(tmp.path("main.cpp"));
        auto one = session.fid(tmp.path("one/choice.h"));
        auto includes = session.project.dep_graph.get_all_includes(main);
        ZASSERT(includes.size() == 1);
        ZEXPECT(includes.front() == one);
    }

    write_cdb(true);
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.total_files == 2);
        ZEXPECT(session.opened.scan.scan_cache_hits == 1);
        auto main = session.fid(tmp.path("main.cpp"));
        auto two = session.fid(tmp.path("two/choice.h"));
        auto includes = session.project.dep_graph.get_all_includes(main);
        ZASSERT(includes.size() == 1);
        ZEXPECT(includes.front() == two);
    }
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.scan_cache_hits == 2);
    }
}

ZEST_CASE(ConditionalModuleUsesCurrentCommand) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("m.cpp", R"(#if ENABLED
export module enabled;
#else
export module disabled;
#endif
)");
    age_file(tmp.path("m.cpp"));
    auto write_cdb = [&](bool enabled) {
        tmp.touch("compile_commands.json",
                  build_cdb_json({
                      {tmp.root, tmp.path("m.cpp"), {enabled ? "-DENABLED=1" : "-DENABLED=0"}}
        }));
    };
    write_cdb(true);
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.project.dep_graph.module_of(session.fid(tmp.path("m.cpp"))) == "enabled");
    }
    write_cdb(false);
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.scan_cache_hits == 1);
        ZEXPECT(session.project.dep_graph.module_of(session.fid(tmp.path("m.cpp"))) == "disabled");
    }
}

ZEST_CASE(DeletedFilePrunedAndRecreated) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"clice_test_deleted_header.h\"\n");
    tmp.touch("clice_test_deleted_header.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("clice_test_deleted_header.h"));
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.project.saved_quick_scans.size() == 2);
    }

    fs::remove(tmp.path("clice_test_deleted_header.h"));
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.total_files == 1);
        ZEXPECT(session.opened.scan.scan_cache_hits == 1);
        auto main = session.fid(tmp.path("main.cpp"));
        ZEXPECT(session.project.dep_graph.get_all_includes(main).empty());
        ZEXPECT(session.project.saved_quick_scans.size() == 1);
        auto util = session.fid(tmp.path("clice_test_deleted_header.h"));
        ZEXPECT(session.project.saved_quick_scans.find(util) == nullptr);
    }

    tmp.touch("clice_test_deleted_header.h", "inline int util() { return 1; }\n");
    age_file(tmp.path("clice_test_deleted_header.h"));
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.total_files == 2);
        ZEXPECT(session.opened.scan.scan_cache_hits == 1);
        auto main = session.fid(tmp.path("main.cpp"));
        auto util = session.fid(tmp.path("clice_test_deleted_header.h"));
        auto includes = session.project.dep_graph.get_all_includes(main);
        ZASSERT(includes.size() == 1);
        ZEXPECT(includes.front() == util);
        ZEXPECT(session.project.saved_quick_scans.size() == 2);
    }
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.scan_cache_hits == 2);
    }
}

ZEST_CASE(ReadOnlyScanDoesNotPersist) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));
    { ProjectSession session(root, Project::OpenOptions::Cache::Write); }

    tmp.touch("util.h", "inline int util() { return 1; }\n");
    age_file(tmp.path("util.h"));
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Read);
        ZEXPECT(session.opened.scan.scan_cache_hits == 1);
        ZEXPECT(!session.project.saved_quick_scans.has_unsaved_state(session.project));
        ZEXPECT(!session.project.has_unsaved_state());
    }
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.scan_cache_hits == 1);
    }
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Read);
        ZEXPECT(session.opened.scan.scan_cache_hits == 2);
    }
}

ZEST_CASE(WriterHandoverSavesCurrentScans) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));

    ProjectSession first(root, Project::OpenOptions::Cache::Write);
    tmp.touch("util.h", "inline int util() { return 1; }\n");
    age_file(tmp.path("util.h"));
    ProjectSession second(root, Project::OpenOptions::Cache::Write);
    ZASSERT(second.project.index_waits);
    ZASSERT(second.project.database == nullptr);
    ZEXPECT(second.opened.scan.scan_cache_hits == 0);
    first.close();

    auto lock = index::WriterLock::acquire(second.project.settings.cache_dir);
    ZASSERT(lock.has_value());
    Project::Opened opened;
    second.project.open_index(std::move(*lock), opened);
    ZEXPECT(opened.unwritable.empty());
    ZEXPECT(second.project.saved_quick_scans.has_unsaved_state(second.project));
    second.save();
    second.close();

    ProjectSession third(root, Project::OpenOptions::Cache::Write);
    ZEXPECT(third.opened.scan.scan_cache_hits == 2);
}

ZEST_CASE(FailedSaveRetriesNewestScans) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));

    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        auto failing =
            std::make_unique<FailingDatabase>(std::move(session.project.database), false);
        auto* storage = failing.get();
        session.project.database = std::move(failing);
        session.save();
        ZEXPECT(storage->real->count(index::BlobKind::QuickScan) == 0);
        ZEXPECT(session.project.saved_quick_scans.has_unsaved_state(session.project));

        tmp.touch("util.h", "inline int util() { return 1; }\n");
        age_file(tmp.path("util.h"));
        session.project.rebuild_dependency_graph();
        session.save();
        ZEXPECT(storage->real->count(index::BlobKind::QuickScan) == 0);
        storage->fail = false;
        session.save();
        ZEXPECT(storage->real->count(index::BlobKind::QuickScan) == 2);
        ZEXPECT(!session.project.saved_quick_scans.has_unsaved_state(session.project));
    }
    ProjectSession session(root, Project::OpenOptions::Cache::Write);
    ZEXPECT(session.opened.scan.scan_cache_hits == 2);
}

ZEST_CASE(AbandonedSaveKeepsNewerScan) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));

    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        std::vector<index::BlobDatabase::Blob> blobs;
        llvm::SmallVector<index::BlobKey, 4> removals;
        session.project.saved_quick_scans.begin_save(session.project, blobs, removals);
        ZEXPECT(session.project.saved_quick_scans.has_unsaved_state(session.project));

        tmp.touch("util.h", "#include \"new.h\"\ninline int util() { return 1; }\n");
        tmp.touch("new.h", "inline int fresh() { return 2; }\n");
        age_file(tmp.path("util.h"));
        age_file(tmp.path("new.h"));
        session.project.rebuild_dependency_graph();
        session.project.saved_quick_scans.abandon_save();
        session.save();
        ZEXPECT(!session.project.saved_quick_scans.has_unsaved_state(session.project));
    }
    ProjectSession session(root, Project::OpenOptions::Cache::Write);
    ZEXPECT(session.opened.scan.total_files == 3);
    ZEXPECT(session.opened.scan.scan_cache_hits == 3);
}

ZEST_CASE(DatabaseResetLeavesScansMemoryOnly) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));

    ProjectSession session(root, Project::OpenOptions::Cache::Write);
    session.save();
    session.project.database.reset();
    tmp.touch("util.h", "inline int util() { return 1; }\n");
    age_file(tmp.path("util.h"));
    session.project.rebuild_dependency_graph();

    ZEXPECT(session.project.saved_quick_scans.size() == 2);
    ZEXPECT(!session.project.saved_quick_scans.has_unsaved_state(session.project));
    ZEXPECT(!session.project.has_unsaved_state());
}

ZEST_CASE(FreshDatabaseRewritesCurrentScans) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        session.project.reopen_fresh_database();
        ZEXPECT(session.project.saved_quick_scans.has_unsaved_state(session.project));
        session.save();
        ZEXPECT(!session.project.saved_quick_scans.has_unsaved_state(session.project));
    }
    ProjectSession session(root, Project::OpenOptions::Cache::Write);
    ZEXPECT(session.opened.scan.scan_cache_hits == 2);
}

ZEST_CASE(CorruptRecordOnlyMissesItsFile) {
    TempDir tmp;
    CanonicalPath root{Spelling::absolute(tmp.root)};
    tmp.touch("main.cpp", "#include \"util.h\"\n");
    tmp.touch("util.h", "inline int util() { return 0; }\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    age_file(tmp.path("main.cpp"));
    age_file(tmp.path("util.h"));
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        session.save();
        auto util = session.fid(tmp.path("util.h"));
        auto key = session.project.index.portable(session.files.resolve(util));
        std::vector<index::BlobDatabase::Blob> blobs{
            {index::BlobKind::QuickScan, key, {std::byte{0xFF}}},
        };
        ZASSERT(session.project.database->write(blobs, {}));
    }
    {
        ProjectSession session(root, Project::OpenOptions::Cache::Write);
        ZEXPECT(session.opened.scan.total_files == 2);
        ZEXPECT(session.opened.scan.scan_cache_hits == 1);
        ZEXPECT(!session.project.index.damaged());
    }
    ProjectSession session(root, Project::OpenOptions::Cache::Write);
    ZEXPECT(session.opened.scan.scan_cache_hits == 2);
}

ZEST_CASE(MovedCheckoutUsesPortablePaths) {
    TempDir tmp;
    CanonicalPath before{Spelling::absolute(tmp.path("before"))};
    CanonicalPath after{Spelling::absolute(tmp.path("after"))};
    auto cache = tmp.path("shared-cache");
    tmp.touch("before/a.cpp", "#include \"util.h\"\n");
    tmp.touch("before/z.cpp", "int z;\n");
    tmp.touch("before/util.h", "inline int util() { return 0; }\n");
    tmp.touch("before/compile_commands.json",
              build_cdb_json({
                  {before.str(), tmp.path("before/a.cpp"), {}},
                  {before.str(), tmp.path("before/z.cpp"), {}}
    }));
    age_file(tmp.path("before/a.cpp"));
    age_file(tmp.path("before/z.cpp"));
    age_file(tmp.path("before/util.h"));
    {
        ProjectSession session(before, Project::OpenOptions::Cache::Write, cache);
        ZEXPECT(session.opened.scan.total_files == 3);
    }

    ZASSERT(!fs::rename(before.str(), after.str()));
    tmp.touch("after/compile_commands.json",
              build_cdb_json({
                  {after.str(), tmp.path("after/z.cpp"), {}},
                  {after.str(), tmp.path("after/a.cpp"), {}}
    }));
    ProjectSession session(after, Project::OpenOptions::Cache::Write, cache);
    ZEXPECT(session.opened.scan.total_files == 3);
    ZEXPECT(session.opened.scan.scan_cache_hits == 3);
}

};  // ZEST_SUITE(SavedQuickScans)

}  // namespace
}  // namespace clice::testing
