module;

#ifndef _WIN32
#include <unistd.h>
#endif

module clice;

import :command.argument;
import :command.database;
import :command.table;
import :unittests.utils.cdb_helper;
import :unittests.utils.cdb_layouts;
import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.file_system;
import :vfs.path;

namespace clice::testing {

namespace {

using namespace std::literals;

ZEST_SUITE(Database) {

#ifndef _WIN32
ZEST_CASE(SymlinkedSourceSpelling) {
    /// A database entry naming a symlinked source compiles under that name,
    /// as the build does; its identity stays the file it points to.
    TempDir tmp;
    tmp.touch("real/main.cpp", "int main() {}\n");
    ZASSERT(::symlink(tmp.path("real/main.cpp").c_str(), tmp.path("main.cpp").c_str()) == 0);
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {}}
    }));
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    ZASSERT(database.load(tmp.path("compile_commands.json")));
    auto argv = render_entry(database, tmp.path("real/main.cpp"));
    ZASSERT(!argv.empty());
    ZEXPECT(llvm::StringRef(argv.back()) == tmp.path("main.cpp"));

    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("real/main.cpp"), {}}
    }));
    ZASSERT(database.load(tmp.path("compile_commands.json")));
    argv = render_entry(database, tmp.path("real/main.cpp"));
    ZASSERT(!argv.empty());
    ZEXPECT(llvm::StringRef(argv.back()) == tmp.path("real/main.cpp"));
};

ZEST_CASE(EachEntryKeepsOwnSpelling) {
    /// Two entries naming one file through different paths keep their own
    /// input spellings and distinct command hashes even with identical flags,
    /// and a reload changing only the spelling reports the file changed.
    TempDir tmp;
    tmp.touch("real/main.cpp", "int main() {}\n");
    tmp.mkdir("link");
    ZASSERT(!fs::create_symlink(tmp.path("real/main.cpp"), tmp.path("link/main.cpp")));
    ZASSERT(!fs::create_symlink(tmp.path("real/main.cpp"), tmp.path("other.cpp")));
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("link/main.cpp"), {"-std=c++20"}},
                  {tmp.root, tmp.path("real/main.cpp"), {"-std=c++20"}},
                  {tmp.root, tmp.path("other.cpp"),     {"-std=c++20"}},
    }));
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    auto source = database.add_source(Spelling::absolute(tmp.path("compile_commands.json")));
    ZASSERT(database.load_source(source));

    auto entries = database.candidate_entries(tmp.path("real/main.cpp"));
    ZASSERT(entries.size() == 3u);
    ZEXPECT(entries[0].command == entries[1].command);
    ZEXPECT(entries[1].command == entries[2].command);
    ZEXPECT(entries[0].input_path(file_table) == Spelling::absolute(tmp.path("link/main.cpp")));
    ZEXPECT(entries[1].input_path(file_table) == Spelling::absolute(tmp.path("real/main.cpp")));
    ZEXPECT(entries[2].input_path(file_table) == Spelling::absolute(tmp.path("other.cpp")));
    ZEXPECT(entries[1].spelling.empty());
    ZEXPECT(!entries[0].spelling.empty());
    ZEXPECT(!entries[2].spelling.empty());

    auto h0 = commands.command_hash_hex(entries[0].command, entries[0].spelling);
    auto h1 = commands.command_hash_hex(entries[1].command, entries[1].spelling);
    auto h2 = commands.command_hash_hex(entries[2].command, entries[2].spelling);
    ZEXPECT(h0 != h1);
    ZEXPECT(h1 != h2);
    ZEXPECT(h0 != h2);
    ZEXPECT(h1 == commands.command_hash_hex(entries[1].command));

    // Reloading a 1-entry database with only the spelling changed (same count
    // and identical flags) reports the file changed.
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("link/main.cpp"), {"-std=c++20"}},
    }));
    ZASSERT(database.reload_and_diff(source));

    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("real/main.cpp"), {"-std=c++20"}},
    }));
    auto diff = database.reload_and_diff(source);
    ZASSERT(diff);
    auto fid = file_table.intern(Spelling::absolute(tmp.path("real/main.cpp")));
    ZEXPECT(ranges::contains(diff->changed, fid));
};

ZEST_CASE(DotDotPastSymlinkKeptUnfolded) {
    TempDir tmp;
    tmp.touch("nested/a.cc", "int a;\n");
    tmp.mkdir("nested/dir");
    tmp.mkdir("plain");
    ZASSERT(!fs::create_symlink(tmp.path("nested/dir"), tmp.path("sym_dir")));
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.path("sym_dir"), "../a.cc",        {"-std=c++20"}},
                  {tmp.path("plain"),   "../nested/a.cc", {"-std=c++20"}},
    }));
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    ZASSERT(database.load(tmp.path("compile_commands.json")));

    auto entries = database.candidate_entries(tmp.path("nested/a.cc"));
    ZASSERT(entries.size() == 2u);
    ZEXPECT(entries[0].input_path(file_table) == Spelling::absolute(tmp.path("sym_dir/../a.cc")));
    ZEXPECT(!entries[0].spelling.empty());
    ZEXPECT(entries[1].input_path(file_table) == Spelling::absolute(tmp.path("nested/a.cc")));
    ZEXPECT(entries[1].spelling.empty());
};
#endif

ZEST_CASE(ResponseFilesRecorded) {
    /// A load records the response files its commands name among its
    /// inputs, the ones it could not read included, so the server can
    /// watch them all.
    TempDir tmp;
    tmp.touch("flags.rsp", "-DFROM_RSP=1\n");
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"),  {"@flags.rsp", "@missing.rsp"}},
                  {tmp.root, tmp.path("other.cpp"), {"@flags.rsp"}                }
    }));
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    auto id = database.add_source(Spelling::absolute(tmp.path("compile_commands.json")));
    ZASSERT(database.load_source(id));
    auto recorded = database.inputs(id);
    ZASSERT(recorded.size() == 3u);
    ZEXPECT(file_table.resolve(recorded[0].file) ==
            CanonicalPath(Spelling::absolute(tmp.path("compile_commands.json"))));
    ZEXPECT(recorded[0].hash);
    ZEXPECT(file_table.resolve(recorded[1].file) ==
            CanonicalPath(Spelling::absolute(path::join(tmp.root, "flags.rsp"))));
    ZEXPECT(recorded[1].hash);
    ZEXPECT(file_table.resolve(recorded[2].file) ==
            CanonicalPath(Spelling::absolute(path::join(tmp.root, "missing.rsp"))));
    ZEXPECT(!recorded[2].hash.has_value());
    ZEXPECT(database.present(id));

    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("main.cpp"), {"@flags.rsp"}}
    }));
    ZASSERT(database.load_source(id));
    ZEXPECT(database.inputs(id).size() == 2u);
};

ZEST_CASE(OptionsFilesRecorded) {
    /// An nvcc command's options files are load inputs like response
    /// files: editing one changes the commands as much as the database.
    TempDir tmp;
    tmp.touch("opts.rsp", "-DFROM_OPTIONS=1\n");
    tmp.touch("more.rsp", "-DFROM_MORE=1\n");
    tmp.touch(
        "compile_commands.json",
        std::format(
            R"([{{"directory": "{}", "file": "kern.cu", "command": "nvcc -optf opts.rsp,missing.rsp --options-file=more.rsp -c kern.cu"}}])",
            json_escape(tmp.root)));
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    auto id = database.add_source(Spelling::absolute(tmp.path("compile_commands.json")));
    ZASSERT(database.load_source(id));
    auto recorded = database.inputs(id);
    ZASSERT(recorded.size() == 4u);
    auto names = [&](std::size_t i, llvm::StringRef name) {
        return file_table.resolve(recorded[i].file) ==
               CanonicalPath(Spelling::absolute(path::join(tmp.root, name)));
    };
    ZEXPECT(names(1, "opts.rsp"));
    ZEXPECT(recorded[1].hash);
    ZEXPECT(names(2, "missing.rsp"));
    ZEXPECT(!recorded[2].hash.has_value());
    ZEXPECT(names(3, "more.rsp"));
    ZEXPECT(recorded[3].hash);
};

ZEST_CASE(MultiCommand) {
    /// A file can have multiple compilation commands (e.g. different configs).
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    database.add_command("/fake", "main.cpp", "clang++ -std=c++17 main.cpp"sv);
    database.add_command("/fake", "main.cpp", "clang++ -std=c++20 main.cpp"sv);
    database.add_command("/fake", "other.cpp", "clang++ -std=c++23 other.cpp"sv);

    auto candidates = database.candidate_entries(fake("main.cpp"));
    ZASSERT(candidates.size() == 2U);

    /// Both commands are present, in file order.
    bool has_17 = false, has_20 = false;
    for(auto& entry: candidates) {
        auto argv = join_command(commands.render_full(entry.command));
        if(llvm::StringRef(argv).contains("-std=c++17"))
            has_17 = true;
        if(llvm::StringRef(argv).contains("-std=c++20"))
            has_20 = true;
    }
    ZEXPECT(has_17);
    ZEXPECT(has_20);

    ZASSERT(database.candidate_entries(fake("other.cpp")).size() == 1U);
};

ZEST_CASE(CandidatesKeepFileOrder) {
    /// A file's entries keep the order their source lists them in:
    /// generators emit configurations in a fixed order, so the first entry
    /// is the same configuration for every file.
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    database.add_command("/fake", "main.cpp", "clang++ -std=c++20 main.cpp"sv);
    database.add_command("/fake", "main.cpp", "clang++ -std=c++17 main.cpp"sv);
    database.add_command("/fake", "other.cpp", "clang++ -std=c++20 other.cpp"sv);
    database.add_command("/fake", "other.cpp", "clang++ -std=c++17 other.cpp"sv);

    ZEXPECT(llvm::StringRef(join_command(render_entry(database, fake("main.cpp"))))
                .contains("-std=c++20"));
    ZEXPECT(llvm::StringRef(join_command(render_entry(database, fake("other.cpp"))))
                .contains("-std=c++20"));
    auto candidates = database.candidate_entries(fake("main.cpp"));
    ZASSERT(candidates.size() == 2U);
    ZEXPECT(candidates[0].ordinal == 0U);
    ZEXPECT(candidates[1].ordinal == 1U);
};

ZEST_CASE(MultipleSources) {
    /// Two sources load side by side; a file present in both keeps one
    /// candidate per source, and reloading one source leaves the other's
    /// entries alone.
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};
    auto dir = json_escape(tmp.root);
    tmp.touch("a/compile_commands.json", R"([{"directory": ")" + dir + R"(", "file": "shared.cpp",
                  "arguments": ["clang++", "-DFROM_A", "shared.cpp"]},
                 {"directory": ")" + dir + R"(", "file": "only_a.cpp",
                  "arguments": ["clang++", "only_a.cpp"]}])");
    tmp.touch("b/compile_commands.json", R"([{"directory": ")" + dir + R"(", "file": "shared.cpp",
                  "arguments": ["clang++", "-DFROM_B", "shared.cpp"]}])");

    auto a = database.add_source(Spelling::absolute(tmp.path("a")));
    auto b = database.add_source(Spelling::absolute(tmp.path("b/compile_commands.json")));
    ZEXPECT(database.add_source(Spelling::absolute(tmp.path("a/compile_commands.json"))) == a);
    ZASSERT(database.load_source(a).value() == 2U);
    ZASSERT(database.load_source(b).value() == 1U);
    ZEXPECT(database.loaded(a));

    auto shared = database.candidate_entries(tmp.path("shared.cpp"));
    ZASSERT(shared.size() == 2U);
    ZEXPECT(shared[0].source == a);
    ZEXPECT(shared[1].source == b);
    ZEXPECT(database.entries().size() == 3U);

    auto diff = database.unload_source(a);
    ZEXPECT(!database.loaded(a));
    ZEXPECT(diff.removed.size() == 1U);
    ZEXPECT(diff.changed.size() == 1U);
    ZEXPECT(database.candidate_entries(tmp.path("shared.cpp")).size() == 1U);
    ZEXPECT(database.candidate_entries(tmp.path("only_a.cpp")).empty());
    ZEXPECT(database.load_source(a).value() == 2U);
    ZEXPECT(database.entries().size() == 3U);
};

ZEST_CASE(LoadReload) {
    /// Loading the same source again replaces all of its entries.
    TempDir tmp;
    auto dir = json_escape(tmp.root);
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase database{file_table, commands};

    auto file_a = tmp.path("a.cpp");
    auto file_b = tmp.path("b.cpp");
    auto cdb_path = tmp.path("compile_commands.json");

    tmp.touch("compile_commands.json", R"([{"directory": ")" + dir + R"(", "file": "a.cpp",
          "arguments": ["clang++", "-std=c++17", "a.cpp"]}])");
    ZASSERT(database.load(cdb_path).value_or(0) == 1U);
    ZEXPECT(llvm::StringRef(join_command(render_entry(database, file_a))).contains("-std=c++17"));

    tmp.touch("compile_commands.json", R"([{"directory": ")" + dir + R"(", "file": "b.cpp",
          "arguments": ["clang++", "-std=c++23", "b.cpp"]}])");
    auto count = database.load(cdb_path).value_or(0);
    ZASSERT(count == 1U);
    ZEXPECT(database.source_count() == 1U);

    ZEXPECT(database.candidate_entries(file_a).empty());
    ZEXPECT(llvm::StringRef(join_command(render_entry(database, file_b))).contains("-std=c++23"));
};

ZEST_CASE(DirectoryAnchorsAtDatabase) {
    /// A relative `directory` resolves against the database's own
    /// directory, as in a database inside a build directory whose entries'
    /// relative files climb out of it, loaded the way a real project is.
    TempDir dir;
    for(auto layout: {"subdir_cdb", "relative_directory"}) {
        write_layout(dir, layout);
    }
    auto layout = [&](auto... parts) {
        return path::join(dir.root, parts...);
    };

    {
        FileTable files;
        CommandTable commands;
        CompilationDatabase database{files, commands};
        ZASSERT(database.load(layout("subdir_cdb", "cmake", "compile_commands.json")).value_or(0) ==
                1U);
        auto candidates = database.candidate_entries(layout("subdir_cdb", "main.cpp"));
        ZASSERT(candidates.size() == 1U);
        ZEXPECT(llvm::StringRef(commands.get(candidates.front().command).directory) ==
                Spelling::absolute(layout("subdir_cdb", "cmake")).str());
        ZEXPECT(
            llvm::StringRef(join_command(render_entry(database, layout("subdir_cdb", "main.cpp"))))
                .contains("OUT"));
    }

    {
        FileTable files;
        CommandTable commands;
        CompilationDatabase database{files, commands};
        ZASSERT(database.load(layout("relative_directory", "compile_commands.json")).value_or(0) ==
                1U);
        auto file = layout("relative_directory", "src", "main.cpp");
        auto candidates = database.candidate_entries(file);
        ZASSERT(candidates.size() == 1U);
        ZEXPECT(llvm::StringRef(commands.get(candidates.front().command).directory) ==
                Spelling::absolute(layout("relative_directory", "src")).str());
        ZEXPECT(llvm::StringRef(join_command(render_entry(database, file))).contains("RELATIVE"));
    }
};

ZEST_CASE(PerFileOption) {
    /// An option naming a file of each unit gives every entry a command of
    /// its own: the load names it. User content setting units apart is the
    /// build's, and commands most entries share are no problem.
    auto option = [](auto spell) {
        FileTable file_table;
        CommandTable commands;
        CompilationDatabase database{file_table, commands};
        for(int i = 0; i < 64; i += 1) {
            auto file = std::format("{}.cpp", i);
            database.add_command("/fake", file, llvm::StringRef(spell(i, file)));
        }
        return per_file_option(commands, database.entries());
    };
    ZEXPECT(option([](int i, llvm::StringRef file) {
                return std::format("clang++ --clice-trace={}.json -DUNIT={} {}", i, i, file);
            }) == "--clice-trace");
    ZEXPECT(option([](int i, llvm::StringRef file) {
                return std::format("clang++ -DUNIT={} {}", i, file);
            }).empty());
    ZEXPECT(option([](int, llvm::StringRef file) {
                return std::format("clang++ --clice-trace=all.json {}", file);
            }).empty());
};

ZEST_CASE(PosixEntries) {
    /// An entry written inside Cygwin or MSYS2 says so by its directory, or,
    /// relative, by the compiler past its launcher; a drive's directory
    /// stays the host's. Elsewhere a POSIX path is the host's own.
#ifdef _WIN32
    ZEXPECT(posix_entry("/c/proj", {"gcc", "-c", "a.c"}));
    ZEXPECT(posix_entry(".", {"ccache", "/cygdrive/d/gcc", "-c", "a.c"}));
    ZEXPECT(!posix_entry(".", {"gcc", "-c", "a.c"}));
    ZEXPECT(!posix_entry("C:/proj", {"/c/gcc", "-c", "a.c"}));
#else
    ZEXPECT(!posix_entry(".", {"/usr/bin/gcc", "-c", "a.c"}));
#endif
}

};  // ZEST_SUITE(Database)

/// path_id that `cdb` assigns to a file under the temp root.
Fid id_of(CompilationDatabase& cdb, TempDir& tmp, llvm::StringRef rel) {
    return cdb.files().intern(Spelling::absolute(path::join(tmp.root, rel)));
}

/// Overwrite compile_commands.json under the temp root (without loading it).
void write_json(TempDir& tmp, llvm::ArrayRef<CDBEntry> entries) {
    tmp.touch("compile_commands.json", build_cdb_json(entries));
}

ZEST_SUITE(ReloadDiff) {

ZEST_CASE(AddedEntry) {
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {}}
    });
    cdb.load(cdb_path);

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {}},
                   {tmp.root, "b.cpp", {}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(diff->added.size() == 1U);
    ZEXPECT(diff->added[0] == id_of(cdb, tmp, "b.cpp"));
    ZEXPECT(diff->removed.empty());
    ZEXPECT(diff->changed.empty());
};

ZEST_CASE(RemovedEntry) {
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {}},
                   {tmp.root, "b.cpp", {}}
    });
    cdb.load(cdb_path);

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(diff->removed.size() == 1U);
    ZEXPECT(diff->removed[0] == id_of(cdb, tmp, "b.cpp"));
    ZEXPECT(diff->added.empty());
    ZEXPECT(diff->changed.empty());
};

ZEST_CASE(ChangedFlag) {
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-DFOO=1"}}
    });
    cdb.load(cdb_path);

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-DFOO=2"}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(diff->changed.size() == 1U);
    ZEXPECT(diff->changed[0] == id_of(cdb, tmp, "a.cpp"));
    ZEXPECT(diff->added.empty());
    ZEXPECT(diff->removed.empty());
};

ZEST_CASE(IdenticalReload) {
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-DFOO=1"}},
                   {tmp.root, "b.cpp", {"-Wall"}  }
    });
    cdb.load(cdb_path);

    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));
    ZEXPECT(diff->empty());
};

ZEST_CASE(ReorderChangesSelection) {
    // Moving whole files around the JSON changes nothing, but swapping one
    // file's entries does: the first entry is its default selection.
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-DA=1"}},
                   {tmp.root, "a.cpp", {"-DB=1"}},
                   {tmp.root, "b.cpp", {}       }
    });
    cdb.load(cdb_path);

    write_json(tmp,
               {
                   {tmp.root, "b.cpp", {}       },
                   {tmp.root, "a.cpp", {"-DB=1"}},
                   {tmp.root, "a.cpp", {"-DA=1"}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(diff);
    ZEXPECT(diff->added.empty());
    ZEXPECT(diff->removed.empty());
    ZEXPECT(diff->changed ==
            llvm::SmallVector<Fid>{file_table.intern(Spelling::absolute(tmp.path("a.cpp")))});
};

ZEST_CASE(CodegenChangeIgnored) {
    // Codegen-only flags leave the command, and with it the entry identity:
    // swapping one for another therefore yields no change.
    // (Note: -O* is NOT codegen-only here — it defines __OPTIMIZE__ and is
    // kept, so an -O change does count; see OptLevelIsSemantic.)
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-fomit-frame-pointer", "-fdata-sections"}}
    });
    cdb.load(cdb_path);

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-fno-omit-frame-pointer", "-ffunction-sections"}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZEXPECT(diff->empty());
};

ZEST_CASE(OptLevelIsSemantic) {
    // Anchors that -O* is semantic (defines __OPTIMIZE__), not codegen-only:
    // changing the optimization level must be reported as a change.
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-O2"}}
    });
    cdb.load(cdb_path);

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-O3"}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(diff->changed.size() == 1U);
    ZEXPECT(diff->changed[0] == id_of(cdb, tmp, "a.cpp"));
    ZEXPECT(diff->added.empty());
    ZEXPECT(diff->removed.empty());
};

ZEST_CASE(MultiEntryOneChanged) {
    // A file with several entries appears in `changed` once, not per entry.
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-DA=1"}},
                   {tmp.root, "a.cpp", {"-DB=1"}}
    });
    cdb.load(cdb_path);

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {"-DA=2"}},
                   {tmp.root, "a.cpp", {"-DB=1"}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(diff->changed.size() == 1U);
    ZEXPECT(diff->changed[0] == id_of(cdb, tmp, "a.cpp"));
    ZEXPECT(diff->added.empty());
    ZEXPECT(diff->removed.empty());
};

ZEST_CASE(FirstLoadAllAdded) {
    // Discovering a CDB for the first time: every file is `added`.
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {}},
                   {tmp.root, "b.cpp", {}}
    });
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(diff->added.size() == 2U);
    ZEXPECT(ranges::contains(diff->added, id_of(cdb, tmp, "a.cpp")));
    ZEXPECT(ranges::contains(diff->added, id_of(cdb, tmp, "b.cpp")));
    ZEXPECT(diff->removed.empty());
    ZEXPECT(diff->changed.empty());
};

ZEST_CASE(CorruptKeepsEntries) {
    // A half-written / corrupt CDB must leave the loaded entries intact and
    // signal failure so the caller retries instead of seeing "no change".
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {}}
    });
    cdb.load(cdb_path);
    ZASSERT(cdb.has_entry(path::join(tmp.root, "a.cpp")));

    tmp.touch("compile_commands.json", "<<< corrupted compile_commands.json >>>");
    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(!diff.has_value());
    ZEXPECT(cdb.has_entry(path::join(tmp.root, "a.cpp")));

    auto file = path::join(tmp.root, "a.cpp");
    auto candidates = cdb.candidate_entries(file);
    ZASSERT(candidates.size() == 1U);
    ZEXPECT(llvm::StringRef(join_command(commands.render_full(candidates.front().command)))
                .contains("-std=c++20"));
};

ZEST_CASE(MissingFileFails) {
    // An unreadable file (deleted, or still locked by the generator) is a
    // failure, not an empty database: entries survive and the caller retries.
    TempDir tmp;
    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    auto cdb_path = tmp.path("compile_commands.json");

    write_json(tmp,
               {
                   {tmp.root, "a.cpp", {}}
    });
    cdb.load(cdb_path);
    fs::remove_all(cdb_path);

    auto diff = cdb.reload_and_diff(cdb.add_source(Spelling::absolute(cdb_path)));

    ZASSERT(!diff.has_value());
    ZEXPECT(cdb.has_entry(path::join(tmp.root, "a.cpp")));
};

};  // ZEST_SUITE(ReloadDiff)

}  // namespace

}  // namespace clice::testing
