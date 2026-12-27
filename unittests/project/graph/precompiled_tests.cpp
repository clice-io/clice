module clice;

import :compile.diagnostic;
import :index.database;
import :index.format;
import :project.command;
import :project.graph.pcm;
import :project.project;
import :support.text;
import :syntax.source_text;
import :unittests.utils.indexer_fixture;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.file_system;
import :vfs.path;

namespace clice::testing {
namespace {

ZEST_SUITE(PrecompiledRecords) {

ZEST_CASE(StaleFormatDropsPch) {
    // A .pch.idx index written under an older index format is
    // unreadable; the format gate drops every PCH entry at load so the
    // pairs rebuild immediately, instead of the mismatch showing up lazily
    // on the first overlay query — which cannot trigger a rebuild.
    TempDir tmp;
    tmp.touch("dep.h", "int x;\n");
    auto dep_path = tmp.path("dep.h");
    std::string records;

    {
        IndexerFixture f;
        open_store(tmp, f.project);
        auto pending = f.project.precompiled_store->begin_store("pch", "k");
        ZASSERT(!fs::write_file(pending.tmp_path, "pch-bytes"));
        ZASSERT(f.project.precompiled_store->commit(std::move(pending)));
        auto aux = f.project.precompiled_store->begin_store_aux("pch", "k");
        ZASSERT(!fs::write_file(aux.tmp_path, "idx-bytes"));
        ZASSERT(f.project.precompiled_store->commit(std::move(aux)));

        auto dep_id = f.project.file_table.intern(Spelling::absolute(dep_path));
        auto& st = f.project.pchs["k"];
        st.blob = "k";
        st.path = "k.pch";
        st.inputs.push_back(
            {.file = dep_id, .version = f.project.file_table.intern_version(dep_id, 7)});
        f.project.mark_precompiled_dirty();
        f.save();

        auto blob = f.project.database->read(index::BlobKind::PrecompiledRecords, "artifacts");
        ZASSERT(bool(blob));
        records = blob.buffer->getBuffer().str();
    }

    {
        // The premise: under the current format the entry loads.
        IndexerFixture f;
        open_store(tmp, f.project);
        f.load();
        ZASSERT(f.project.pchs.size() == std::size_t(1));

        // Put back the blob as an older binary would have written it.
        auto current = std::format("\"pch_index_format\":{}", index::index_format_version);
        auto stale = std::format("\"pch_index_format\":{}", index::index_format_version - 1);
        auto pos = records.find(current);
        ZASSERT(pos != std::string::npos);
        records.replace(pos, current.size(), stale);
        index::BlobDatabase::Blob blob{index::BlobKind::PrecompiledRecords,
                                       "artifacts",
                                       copy_bytes(records)};
        ZASSERT(f.project.database->write(blob, {}));
    }

    IndexerFixture f;
    open_store(tmp, f.project);
    f.load();
    ZASSERT(f.project.pchs.empty());
}

ZEST_CASE(WholeFileRequiresAuxIndex) {
    // Every PCH — preamble and build-declared whole-file alike — pairs with
    // a pch.idx aux blob (carrying include-cleaner pragmas for whole-file
    // PCHs): an entry missing its aux blob is an incomplete pair and goes.
    TempDir tmp;

    {
        IndexerFixture f;
        open_store(tmp, f.project);
        for(auto key: {"whole_ok", "whole_half", "preamble_half"}) {
            auto pending = f.project.precompiled_store->begin_store("pch", key);
            ZASSERT(!fs::write_file(pending.tmp_path, "pch-bytes"));
            ZASSERT(f.project.precompiled_store->commit(std::move(pending)));
            auto& st = f.project.pchs[key];
            st.blob = key;
            st.path = std::string(key) + ".pch";
        }
        auto aux = f.project.precompiled_store->begin_store_aux("pch", "whole_ok");
        ZASSERT(!fs::write_file(aux.tmp_path, "idx-bytes"));
        ZASSERT(f.project.precompiled_store->commit(std::move(aux)));
        f.project.pchs["whole_ok"].whole_file = true;
        f.project.pchs["whole_half"].whole_file = true;
        f.project.mark_precompiled_dirty();
        f.save();
    }

    IndexerFixture f;
    open_store(tmp, f.project);
    f.load();
    ZEXPECT(f.project.pchs.size() == std::size_t(1));
    auto whole = f.project.pchs.find("whole_ok");
    ZASSERT(whole != f.project.pchs.end());
    ZEXPECT(whole->second.whole_file);
    ZEXPECT(!whole->second.path.empty());
    ZEXPECT(!whole->second.index_path.empty());
}

ZEST_CASE(LookedAgainNotRecorded) {
    // A PCH a save asked to look again for the files it did not find goes
    // unrecorded: a restart before its rebuild builds it again too.
    TempDir tmp;

    {
        IndexerFixture f;
        open_store(tmp, f.project);
        for(auto key: {"kept", "asked"}) {
            auto pending = f.project.precompiled_store->begin_store("pch", key);
            ZASSERT(!fs::write_file(pending.tmp_path, "pch-bytes"));
            ZASSERT(f.project.precompiled_store->commit(std::move(pending)));
            auto aux = f.project.precompiled_store->begin_store_aux("pch", key);
            ZASSERT(!fs::write_file(aux.tmp_path, "idx-bytes"));
            ZASSERT(f.project.precompiled_store->commit(std::move(aux)));
            auto& st = f.project.pchs[key];
            st.blob = key;
            st.path = std::string(key) + ".pch";
            st.whole_file = true;
        }
        f.project.look_again("asked");
        f.save();
    }

    IndexerFixture f;
    open_store(tmp, f.project);
    f.load();
    ZEXPECT(f.project.pchs.size() == std::size_t(1));
    ZEXPECT(f.project.pchs.contains("kept"));
}

ZEST_CASE(OlderRecordsLoad) {
    // Records an older binary wrote have no `trials`, but its header modes:
    // the PCH and PCM entries beside them still load.
    TempDir tmp;
    tmp.touch("dep.h", "int x;\n");
    auto dep_path = tmp.path("dep.h");

    {
        IndexerFixture f;
        open_store(tmp, f.project);
        auto pending = f.project.precompiled_store->begin_store("pch", "k");
        ZASSERT(!fs::write_file(pending.tmp_path, "pch-bytes"));
        ZASSERT(f.project.precompiled_store->commit(std::move(pending)));
        auto aux = f.project.precompiled_store->begin_store_aux("pch", "k");
        ZASSERT(!fs::write_file(aux.tmp_path, "idx-bytes"));
        ZASSERT(f.project.precompiled_store->commit(std::move(aux)));
        auto dep_id = f.project.file_table.intern(Spelling::absolute(dep_path));
        auto& st = f.project.pchs["k"];
        st.blob = "k";
        st.path = "k.pch";
        st.inputs.push_back(
            {.file = dep_id, .version = f.project.file_table.intern_version(dep_id, 7)});
        f.project.mark_precompiled_dirty();
        f.save();

        auto blob = f.project.database->read(index::BlobKind::PrecompiledRecords, "artifacts");
        ZASSERT(bool(blob));
        std::string records = blob.buffer->getBuffer().str();
        auto trials = std::string_view(R"("trials":[])");
        auto pos = records.find(trials);
        ZASSERT(pos != std::string::npos);
        records.replace(pos, trials.size(), R"("header_modes":[])");
        index::BlobDatabase::Blob older{index::BlobKind::PrecompiledRecords,
                                        "artifacts",
                                        copy_bytes(records)};
        ZASSERT(f.project.database->write(older, {}));
    }

    IndexerFixture f;
    open_store(tmp, f.project);
    f.load();
    ZASSERT(f.project.pchs.size() == std::size_t(1));
}

ZEST_CASE(DeplessPcmDropped) {
    // A dep-less PCM entry is an unvalidatable snapshot (the key embeds
    // no content): trusted, it would blindly serve a stale PCM after an
    // offline edit. Load drops it so the module rebuilds once.
    TempDir tmp;
    tmp.touch("mod.cppm", "export module m;\n");
    auto src = tmp.path("mod.cppm");

    {
        IndexerFixture f;
        open_store(tmp, f.project);
        auto pending = f.project.precompiled_store->begin_store("pcm", "k");
        ZASSERT(!fs::write_file(pending.tmp_path, "pcm-bytes"));
        ZASSERT(f.project.precompiled_store->commit(std::move(pending)));

        auto& st =
            f.project.pcms[module_node(f.project.file_table.intern(Spelling::absolute(src)))];
        st.path = "m.pcm";
        st.key = "k";
        st.blob = "k";
        f.project.mark_precompiled_dirty();
        f.save();

        // The premise: the dep-less entry was persisted, so the tail
        // assertion exercises the load-side drop, not a write-side skip.
        auto blob = f.project.database->read(index::BlobKind::PrecompiledRecords, "artifacts");
        ZASSERT(bool(blob));
        ZASSERT(blob.buffer->getBuffer().contains("\"key\":\"k\""));
    }

    IndexerFixture f;
    open_store(tmp, f.project);
    f.load();
    ZASSERT(f.project.pcms.empty());
    ZEXPECT(!f.project.precompiled_store->find("pcm", "k"));
}

ZEST_CASE(SelfContainmentPersisted) {
    // A self-containment check's result rides the precompiled records,
    // either result, with what it read: a restart over unchanged files
    // adopts it instead of running the check again; one over a changed file
    // it read does not.
    TempDir tmp;
    tmp.touch("utils.h", "inline int f();\n");
    tmp.touch("dep.h", "int x;\n");
    tmp.touch("alone.h", "int y;\n");
    auto path = tmp.path("utils.h");
    auto dep_path = tmp.path("dep.h");
    auto alone_path = tmp.path("alone.h");

    {
        IndexerFixture f;
        open_store(tmp, f.project);
        auto& files = f.project.file_table;
        auto id = files.intern(Spelling::absolute(path));
        auto dep = files.intern(Spelling::absolute(dep_path));
        auto alone = files.intern(Spelling::absolute(alone_path));
        f.project.commit_self_containment({id, 1},
                                          false,
                                          current_input(files, id)->version,
                                          {*current_input(files, dep)});
        f.project.commit_self_containment({alone, 1},
                                          true,
                                          current_input(files, alone)->version,
                                          {});
        f.save();
    }

    {
        IndexerFixture f;
        open_store(tmp, f.project);
        f.load();
        auto& files = f.project.file_table;
        auto id = files.intern(Spelling::absolute(path));
        auto alone = files.intern(Spelling::absolute(alone_path));
        ZEXPECT(f.project.self_contained({id, 1}, false) == false);
        ZEXPECT(f.project.self_contained({alone, 1}, false) == true);
    }

    tmp.touch("dep.h", "int z;\n");
    IndexerFixture f;
    open_store(tmp, f.project);
    f.load();
    auto id = f.project.file_table.intern(Spelling::absolute(path));
    ZEXPECT(!f.project.self_contained({id, 1}, false).has_value());
}

ZEST_CASE(SelfContainmentRescored) {
    // A result judged under another scoring of the check's diagnostics, an
    // older binary's, is dropped: the header is checked again.
    TempDir tmp;
    tmp.touch("alone.h", "int y;\n");
    auto path = tmp.path("alone.h");
    std::string records;
    {
        IndexerFixture f;
        open_store(tmp, f.project);
        auto& files = f.project.file_table;
        auto alone = files.intern(Spelling::absolute(path));
        f.project.commit_self_containment({alone, 1},
                                          true,
                                          current_input(files, alone)->version,
                                          {});
        records = f.project.serialize_precompiled_records();
    }
    auto scoring = std::format(R"("trials_scoring":{})", self_containment_rule);
    auto at = records.find(scoring);
    ZASSERT(at != std::string::npos);

    IndexerFixture f;
    open_store(tmp, f.project);
    f.project.load_precompiled_records(records);
    auto alone = f.project.file_table.intern(Spelling::absolute(path));
    ZEXPECT(f.project.self_contained({alone, 1}, false) == true);

    records.replace(at, scoring.size(), R"("trials_scoring":0)");
    IndexerFixture older;
    open_store(tmp, older.project);
    older.project.load_precompiled_records(records);
    alone = older.project.file_table.intern(Spelling::absolute(path));
    ZEXPECT(!older.project.self_contained({alone, 1}, false).has_value());
}

ZEST_CASE(BufferScanChecksSnapshot) {
    TempDir tmp;
    tmp.touch("a.h", "import m;\n");
    auto header = tmp.path("a.h");

    IndexerFixture f;
    auto& files = f.project.file_table;
    auto id = files.intern(Spelling::absolute(header));
    auto snapshot = current_input(files, id);
    ZASSERT(snapshot.has_value());

    Resolution resolution;
    resolution.directory = tmp.root;
    resolution.arguments = {"clang++", "-std=c++20", "-x", "c++", "-fsyntax-only", header};
    resolution.inputs = {*snapshot};
    SourceText buffer("import m;\nint edited;\n");

    auto scan = [&] {
        auto [imports] = async::run(f.project.scan_imports(id, resolution, &buffer));
        return std::move(*imports);
    };

    scan();
    ZEXPECT(f.project.import_scan_runs == 1u);

    // Unchanged disk snapshot hits buffer_scans even though the buffer differs
    // from the file on disk.
    scan();
    ZEXPECT(f.project.import_scan_runs == 1u);

    // A disk change to the snapshotted header invalidates buffer_scans.
    tmp.touch("a.h", "// updated on disk\nimport m;\n");
    files.disk.end_turn();
    scan();
    ZEXPECT(f.project.import_scan_runs == 2u);
}

};  // ZEST_SUITE(PrecompiledRecords)

}  // namespace
}  // namespace clice::testing
