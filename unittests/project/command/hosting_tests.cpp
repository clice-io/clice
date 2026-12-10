module;

#ifndef _WIN32
#include <unistd.h>
#endif

module clice;

import :command.table;
import :compile.diagnostic;
import :index.project_index;
import :index.project_index.manifest;
import :project.command;
import :project.members;
import :project.project;
import :unittests.utils;
import :unittests.utils.cdb_helper;
import :unittests.utils.platform;
import :unittests.utils.project_fixture;
import :unittests.utils.temp_dir;

namespace clice::testing {

namespace {

/// A project whose `*.cpp` under `tmp` compile with a default command.
struct TreeProject {
    TempDir tmp;
    FileTable files;
    Project project{files};

    TreeProject() {
        project.settings.rules.push_back(
            Rule{.patterns = {"**/*.cpp"}, .default_command = std::string("clang++")});
        project.root = CanonicalPath(Spelling::absolute(tmp.root));
        skip_toolchain_query(project);
    }

    /// Write the file and name it.
    Fid write(llvm::StringRef path, llvm::StringRef content) {
        tmp.touch(path, content);
        return project.file_table.intern(Spelling::absolute(tmp.path(path)));
    }

    /// The version of the file holding `content`.
    std::uint32_t version(Fid file, llvm::StringRef content) {
        return project.file_table.intern_version(file, llvm::xxh3_64bits(content)).raw;
    }

    /// The include tree `host`'s first command takes.
    TreeRequest tree(Fid host) {
        return project.tree_request(host, project.candidates(host).front());
    }

    /// The host ranking first for `header`.
    std::optional<Host> host(Fid header) {
        return project.find_ranked_host(header).host;
    }

    /// Record `manifest` as the index of `unit`, built under the command
    /// the build gives it.
    void index(Fid unit, index::TUManifest manifest) {
        manifest.command = project.command_identity(unit);
        project.index.apply_manifest(unit, std::move(manifest));
    }

    /// include_chains under `host`'s first command.
    std::optional<llvm::SmallVector<Host>> chains(Fid host, Fid header) {
        return project.include_chains(tree(host), header);
    }
};

ZEST_SUITE(Hosting) {

ZEST_CASE(SourcePriorityBeatsProximity) {
    /// Two units include the header; the one compiled from the database
    /// the header's rule names ranks first even though the other sits next
    /// to the header, and it is the default host.
    TempDir tmp;
    tmp.touch("lib/x.h", "");
    tmp.touch("lib/near.cpp", R"(#include "x.h")");
    tmp.touch("src/far.cpp", R"(#include "../lib/x.h")");
    tmp.touch("cmake/compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("lib/near.cpp"), {}}
    }));
    tmp.touch("lib/cmake/compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("src/far.cpp"), {}}
    }));

    FileTable files;

    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"lib/**"}, .compile_commands = {"lib/cmake"}});
    project.settings.rules.push_back(Rule{.compile_commands = {"cmake"}});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    for(auto source: project.rules.declared_databases()) {
        project.cdb.load(source);
    }

    auto header = project.file_table.intern(Spelling::absolute(tmp.path("lib/x.h")));
    auto near = project.file_table.intern(Spelling::absolute(tmp.path("lib/near.cpp")));
    auto far = project.file_table.intern(Spelling::absolute(tmp.path("src/far.cpp")));
    project.dep_graph.set_includes(near, 0, {{header}});
    project.dep_graph.set_includes(far, 0, {{header}});
    project.dep_graph.build_reverse_map();

    auto ranked = project.ranked_hosts(header);
    ZASSERT(ranked.size() == 2u);
    ZEXPECT(ranked[0] == far);
    ZEXPECT(ranked[1] == near);
    /// The search waits for the first one's include tree.
    auto search = project.find_ranked_host(header);
    ZEXPECT(!search.host.has_value());
    ZASSERT(search.missing);
    ZEXPECT(search.missing->key.first == far);
};

ZEST_CASE(ProximityWithinSource) {
    /// Same database: the unit sharing the header's stem wins, then the one
    /// in its directory; a unit the build does not compile is no host.
    TempDir tmp;
    tmp.touch("src/x.h", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(Rule{
        .patterns = {"src/**", "other/**"},
        .default_command = std::string("clang++")
    });
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);

    auto header = project.file_table.intern(Spelling::absolute(tmp.path("src/x.h")));
    auto same_stem = project.file_table.intern(Spelling::absolute(tmp.path("other/x.cpp")));
    auto same_dir = project.file_table.intern(Spelling::absolute(tmp.path("src/y.cpp")));
    auto elsewhere = project.file_table.intern(Spelling::absolute(tmp.path("other/z.cpp")));
    auto not_compiled = project.file_table.intern(Spelling::absolute(tmp.path("skip/w.cpp")));
    for(auto host: {same_stem, same_dir, elsewhere, not_compiled}) {
        project.dep_graph.set_includes(host, 0, {{header}});
    }
    project.dep_graph.build_reverse_map();

    auto ranked = project.ranked_hosts(header);
    ZASSERT(ranked.size() == 3u);
    ZEXPECT(ranked[0] == same_stem);
    ZEXPECT(ranked[1] == same_dir);
    ZEXPECT(ranked[2] == elsewhere);

    /// Equal scores fall back to path order, so the ranking is stable.
    auto first = project.file_table.intern(Spelling::absolute(tmp.path("other/aaa.cpp")));
    auto second = project.file_table.intern(Spelling::absolute(tmp.path("other/bbb.cpp")));
    project.dep_graph.set_includes(second, 0, {{header}});
    project.dep_graph.set_includes(first, 0, {{header}});
    project.dep_graph.build_reverse_map();
    ranked = project.ranked_hosts(header);
    ZASSERT(ranked.size() == 5u);
    ZEXPECT(ranked[2] == first);
    ZEXPECT(ranked[3] == second);
    ZEXPECT(ranked[4] == elsewhere);
};

ZEST_CASE(ProximityByDirectories) {
    /// Closeness counts whole directories: `a/b/x.h` is as near the units
    /// of `a/` as `a/bc/` is, and those go no deeper.
    TempDir tmp;
    tmp.touch("a/b/x.h", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"a/**"}, .default_command = std::string("clang++")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);

    auto header = project.file_table.intern(Spelling::absolute(tmp.path("a/b/x.h")));
    auto parent = project.file_table.intern(Spelling::absolute(tmp.path("a/zz.cpp")));
    auto cousin = project.file_table.intern(Spelling::absolute(tmp.path("a/bc/z.cpp")));
    for(auto host: {parent, cousin}) {
        project.dep_graph.set_includes(host, 0, {{header}});
    }
    project.dep_graph.build_reverse_map();

    auto ranked = project.ranked_hosts(header);
    ZASSERT(ranked.size() == 2u);
    ZEXPECT(ranked[0] == parent);
    ZEXPECT(ranked[1] == cousin);
};

ZEST_CASE(HostsMatchLanguage) {
    /// A C unit never hosts a C++ header; an ambiguous `.h` takes any host.
    TempDir tmp;
    tmp.touch("shared/types.hpp", "");
    tmp.touch("shared/plain.h", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"c/**"}, .default_command = std::string("clang")});
    project.settings.rules.push_back(
        Rule{.patterns = {"mac/**"}, .default_command = std::string("clang++")});
    project.settings.rules.push_back(
        Rule{.patterns = {"gpu/**"}, .default_command = std::string("clang++ -x cuda")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    /// A unit created later joins the build at the next workspace poll.
    auto create = [&](llvm::StringRef path) {
        tmp.touch(path, "");
        project.refresh_default_sources(walk_sources(project.rules.source_walk()));
        project.commands_epoch += 1;
        return project.file_table.intern(Spelling::absolute(tmp.path(path)));
    };

    auto hpp = project.file_table.intern(Spelling::absolute(tmp.path("shared/types.hpp")));
    auto plain = project.file_table.intern(Spelling::absolute(tmp.path("shared/plain.h")));
    auto impl = project.file_table.intern(Spelling::absolute(tmp.path("c/impl.c")));
    project.dep_graph.set_includes(impl, 0, {{hpp}, {plain}});
    project.dep_graph.build_reverse_map();

    ZEXPECT(project.ranked_hosts(hpp).empty());
    ZEXPECT(project.ranked_hosts(plain) == llvm::SmallVector<Fid>{impl});

    /// A source borrows only its own language: a `.cl` or a `.m` next to
    /// the C unit would compile as C under its command.
    auto kernel_cl = project.file_table.intern(Spelling::absolute(tmp.path("c/kernel.cl")));
    auto objc = project.file_table.intern(Spelling::absolute(tmp.path("c/new.m")));
    ZEXPECT(!project.borrowed_command(kernel_cl, false).has_value());
    ZEXPECT(!project.borrowed_command(objc, false).has_value());

    /// An Objective-C++ unit is C++ with more: it hosts a C++ header.
    auto impl_mm = create("mac/impl.mm");
    project.dep_graph.set_includes(impl_mm, 0, {{hpp}});
    project.dep_graph.build_reverse_map();
    ZEXPECT(project.ranked_hosts(hpp) == llvm::SmallVector<Fid>{impl_mm});

    /// A CUDA unit is C++ with device code: it hosts a C++ header.
    auto kernel = create("gpu/kernel.cu");
    project.dep_graph.set_includes(kernel, 0, {{hpp}});
    project.dep_graph.build_reverse_map();
    ZEXPECT(project.ranked_hosts(hpp) == (llvm::SmallVector<Fid>{kernel, impl_mm}));

    /// Only headers get that latitude: a C++ source borrowing the CUDA
    /// command would compile as CUDA.
    auto gpu_header = project.file_table.intern(Spelling::absolute(tmp.path("gpu/new.hpp")));
    auto gpu_source = project.file_table.intern(Spelling::absolute(tmp.path("gpu/new.cpp")));
    ZEXPECT(project.borrowed_command(gpu_header, false)->from() == kernel);
    ZEXPECT(!project.borrowed_command(gpu_source, false).has_value());

    /// A host offers only the commands that fit the header: with a C entry
    /// first and a C++ one second, a `.hpp` sees the second alone.
    tmp.touch("dual/impl.c", "");
    auto dual = project.file_table.intern(Spelling::absolute(tmp.path("dual/impl.c")));
    auto dual_hpp = project.file_table.intern(Spelling::absolute(tmp.path("dual/x.hpp")));
    auto c_command = std::format("clang -x c {}", tmp.path("dual/impl.c"));
    auto cxx_command = std::format("clang++ -x c++ {}", tmp.path("dual/impl.c"));
    project.cdb.add_command(tmp.root, tmp.path("dual/impl.c"), llvm::StringRef(c_command));
    auto cxx =
        *project.cdb.add_command(tmp.root, tmp.path("dual/impl.c"), llvm::StringRef(cxx_command));
    project.dep_graph.set_includes(dual, 0, {{dual_hpp}});
    project.dep_graph.build_reverse_map();
    auto fitting = project.candidates(dual_hpp, dual);
    ZASSERT(fitting.size() == 1u);
    ZEXPECT(fitting.front().base == cxx.command);
    ZEXPECT(project.ranked_hosts(dual_hpp) == llvm::SmallVector<Fid>{dual});
};

ZEST_CASE(BorrowSibling) {
    /// A file without a command borrows from a unit in its directory, the
    /// one sharing its stem before the first by name; a `.c` only from a C
    /// unit, and nothing when the build has none.
    TempDir tmp;
    tmp.touch("src/aaa.cpp", "");
    tmp.touch("src/x.cpp", "");
    tmp.touch("src/x.h", "");
    tmp.touch("src/new.cpp", "");
    tmp.touch("src/plain.c", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"src/*.cpp"}, .default_command = std::string("clang++")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);

    auto header = project.file_table.intern(Spelling::absolute(tmp.path("src/x.h")));
    auto same_stem = project.file_table.intern(Spelling::absolute(tmp.path("src/x.cpp")));
    auto first = project.file_table.intern(Spelling::absolute(tmp.path("src/aaa.cpp")));
    auto other = project.file_table.intern(Spelling::absolute(tmp.path("src/other.cpp")));
    auto plain = project.file_table.intern(Spelling::absolute(tmp.path("src/plain.c")));
    ZEXPECT(project.borrowed_command(header, false)->from() == same_stem);
    ZEXPECT(project.borrowed_command(other, false)->from() == first);
    ZEXPECT(!project.borrowed_command(plain, false).has_value());
};

ZEST_CASE(BorrowCxxDriverC) {
    /// A `.c` borrows from a `.c` unit its C++ driver compiles as C++.
    TempDir tmp;
    tmp.touch("lib/a.c", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"lib/*.c"}, .default_command = std::string("clang++")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);

    auto borrower = project.file_table.intern(Spelling::absolute(tmp.path("lib/new.c")));
    auto unit = project.file_table.intern(Spelling::absolute(tmp.path("lib/a.c")));
    ZEXPECT(project.borrowed_command(borrower, false)->from() == unit);
};

ZEST_CASE(BorrowByDirectories) {
    /// Away from every unit's directory, a file borrows from the unit the
    /// fewest directories off, not the one sharing the longest spelling.
    TempDir tmp;
    tmp.touch("a/zz.cpp", "");
    tmp.touch("a/bc/z.cpp", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"a/**"}, .default_command = std::string("clang++")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);

    auto borrower = project.file_table.intern(Spelling::absolute(tmp.path("a/b/new.cpp")));
    auto parent = project.file_table.intern(Spelling::absolute(tmp.path("a/zz.cpp")));
    ZEXPECT(project.borrowed_command(borrower, false)->from() == parent);
};

ZEST_CASE(BorrowSearchDir) {
    /// A header under a command's header search directory borrows that
    /// command — the entry that searches there, not the unit's first —
    /// over the unit closest by path; a source there borrows the closest.
    TempDir tmp;
    tmp.touch("include/api/new.h", "");
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    auto add = [&](llvm::StringRef file, llvm::StringRef flags) {
        tmp.touch(file, "");
        auto command = std::format("clang++ {} {}", flags, tmp.path(file));
        return *project.cdb.add_command(tmp.root, tmp.path(file), llvm::StringRef(command));
    };
    add("zzz/lib.cpp", "");
    auto searching = add("zzz/lib.cpp", "-Iinclude");
    auto near = add("include/near.cpp", "");

    auto header = project.file_table.intern(Spelling::absolute(tmp.path("include/api/new.h")));
    auto borrowed = project.borrowed_command(header, false);
    ZASSERT(borrowed);
    ZEXPECT(borrowed->from() == searching.file);
    ZEXPECT(borrowed->base == searching.command);

    auto source = project.file_table.intern(Spelling::absolute(tmp.path("include/api/new.cpp")));
    ZEXPECT(project.borrowed_command(source, false)->from() == near.file);
};

#ifndef _WIN32
ZEST_CASE(BorrowSearchDirSymlink) {
    /// A header a command's search directory reaches through a symlink
    /// borrows that command, over the unit beside the header's real path.
    TempDir tmp;
    tmp.touch("vendor/real/orphan.h", "");
    tmp.touch("a/main.cpp", "");
    ZASSERT(::symlink(tmp.path("vendor/real").c_str(), tmp.path("a/inc").c_str()) == 0);
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    auto add = [&](llvm::StringRef file, llvm::StringRef flags) {
        tmp.touch(file, "");
        auto command = std::format("clang++ {} {}", flags, tmp.path(file));
        return *project.cdb.add_command(tmp.root, tmp.path(file), llvm::StringRef(command));
    };
    auto searching = add("a/main.cpp", std::format("-I{}", tmp.path("a/inc")));
    add("vendor/b.cpp", "");

    auto header = project.file_table.intern(Spelling::absolute(tmp.path("vendor/real/orphan.h")));
    auto borrowed = project.borrowed_command(header, false);
    ZASSERT(borrowed);
    ZEXPECT(borrowed->from() == searching.file);
};
#endif

ZEST_CASE(CommandlessRuleCoversNothing) {
    /// A rule whose default command is no compile command makes no file a
    /// unit: nothing is a member, and nothing has a command to borrow.
    TempDir tmp;
    tmp.touch("src/a.cpp", "");
    tmp.touch("src/b.cpp", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(Rule{.default_command = std::string("ccache")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    ZEXPECT(project.members().empty());
    ZEXPECT(!project.is_unit(project.file_table.intern(Spelling::absolute(tmp.path("src/a.cpp")))));
    auto header = project.file_table.intern(Spelling::absolute(tmp.path("src/new.h")));
    ZEXPECT(!project.borrowed_command(header, false).has_value());
};

ZEST_CASE(BorrowAcrossModules) {
    /// A C++ source and a C++ module unit borrow from each other: the first
    /// module interface among `.cpp` units borrows their command, and an
    /// implementation unit its interface's.
    TempDir tmp;
    tmp.touch("src/a.cpp", "");
    tmp.touch("mods/m.cppm", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"src/*.cpp"}, .default_command = std::string("clang++")});
    project.settings.rules.push_back(
        Rule{.patterns = {"mods/*.cppm"}, .default_command = std::string("clang++ -std=c++20")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);

    auto intern = [&](llvm::StringRef file) {
        return project.file_table.intern(Spelling::absolute(tmp.path(file)));
    };
    ZEXPECT(project.borrowed_command(intern("src/first.cppm"), false)->from() ==
            intern("src/a.cpp"));
    ZEXPECT(project.borrowed_command(intern("mods/m_impl.cpp"), false)->from() ==
            intern("mods/m.cppm"));
};

ZEST_CASE(NestedProjectRecordsNothing) {
    /// A file saved in a subdirectory with a configuration file of its own
    /// is that project's: it is recorded as no provisional member here.
    TempDir tmp;
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    tmp.touch("sub/clice.toml", "");
    tmp.touch("sub/new.cpp", "");
    tmp.touch("plain/new.cpp", "");

    ZEXPECT(!project.record_provisional(files.intern(Spelling::absolute(tmp.path("sub/new.cpp")))));
    ZEXPECT(
        project.record_provisional(files.intern(Spelling::absolute(tmp.path("plain/new.cpp")))));
    ZEXPECT(project.provisional.files().size() == 1u);
};

ZEST_CASE(ProvisionalMembers) {
    /// A recorded file is a member while no unit hosts it: under the command
    /// it borrows from a unit, else the builtin one. Members borrow only from the
    /// units the build declares; a file outside the build borrows from one,
    /// the command still the unit's. An entry listing it takes over from
    /// the record.
    TempDir tmp;
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    auto add = [&](llvm::StringRef driver, llvm::StringRef file) {
        tmp.touch(file, "");
        auto command = std::format("{} {}", driver, tmp.path(file));
        return *project.cdb.add_command(tmp.root, tmp.path(file), llvm::StringRef(command));
    };
    auto intern = [&](llvm::StringRef file) {
        tmp.touch(file, "");
        return project.file_table.intern(Spelling::absolute(tmp.path(file)));
    };
    auto unit = add("clang++", "src/b.cpp");

    auto saved = intern("src/a_new.cpp");
    ZEXPECT(project.record_provisional(saved));
    ZEXPECT(!project.record_provisional(saved));
    ZEXPECT(project.refresh_provisional().added == llvm::SmallVector<Fid>{saved});
    ZEXPECT(project.is_unit(saved));
    auto commands = project.candidates(saved);
    ZASSERT(commands.size() == 1u);
    ZEXPECT(commands.front().source == CommandSource::Borrowed);
    ZEXPECT(project.members().back() == saved);

    /// `a_new.cpp` sorts first in the directory: a file outside the build
    /// borrows from it, never a member, and what it borrows is `b.cpp`'s.
    project.commands_epoch += 1;
    auto other = intern("src/other.cpp");
    ZEXPECT(project.borrowed_command(other, false)->from() == unit.file);
    auto chained = project.borrowed_command(other, true);
    ZASSERT(chained);
    ZEXPECT(chained->from() == unit.file);
    ZEXPECT(chained->base == unit.command);

    /// A unit sorting before `b.cpp` lends instead: the member's command
    /// changes with it.
    add("clang++ -DSIBLING", "src/a.cpp");
    project.commands_epoch += 1;
    ZEXPECT(project.refresh_provisional().changed == llvm::SmallVector<Fid>{saved});

    /// No C unit lends to a `.c` yet: a member under the builtin command
    /// until one does.
    auto c_file = intern("src/new.c");
    project.record_provisional(c_file);
    ZEXPECT(project.refresh_provisional().added == llvm::SmallVector<Fid>{c_file});
    ZEXPECT(project.candidates(c_file).front().source == CommandSource::Fallback);
    add("clang", "src/legacy.c");
    project.commands_epoch += 1;
    ZEXPECT(project.refresh_provisional().changed == llvm::SmallVector<Fid>{c_file});
    ZEXPECT(project.candidates(c_file).front().source == CommandSource::Borrowed);

    /// A file a unit includes keeps compiling in its includer's context.
    auto included = intern("src/table.cpp");
    project.record_provisional(included);
    project.dep_graph.set_includes(unit.file, 0, {{included}});
    project.dep_graph.build_reverse_map();
    ZEXPECT(project.refresh_provisional().empty());
    ZEXPECT(!project.is_unit(included));

    /// Only a declared unit's include keeps a file out: one a provisional
    /// member includes joins too, whichever of the two sorts first.
    auto inner = intern("src/c_inner.cpp");
    auto outer = intern("src/c_outer.cpp");
    project.record_provisional(inner);
    project.record_provisional(outer);
    project.dep_graph.set_includes(outer, 0, {{inner}});
    ZEXPECT(project.refresh_provisional().added == (llvm::SmallVector<Fid>{inner, outer}));

    /// An entry listing the file takes over; the record goes.
    add("clang++", "src/a_new.cpp");
    ZEXPECT(project.refresh_provisional().empty());
    ZEXPECT(!project.provisional.recorded(saved));
    ZEXPECT(project.candidates(saved).front().source == CommandSource::Database);
};

ZEST_CASE(MembersBorrowDeclaredUnits) {
    /// Two members borrowing one unit's command, the unit then leaving the
    /// database: both borrow the remaining unit's, never each other's, which
    /// would still be the command of the unit gone.
    TempDir tmp;
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    skip_toolchain_query(project);
    tmp.touch("src/a.cpp", "");
    tmp.touch("other/z.cpp", "");
    auto entries = [&](llvm::ArrayRef<CDBEntry> units) {
        write_cdb(tmp, project.cdb, build_cdb_json(units));
    };
    entries({
        {tmp.root, tmp.path("src/a.cpp"),   {"-DGONE"}},
        {tmp.root, tmp.path("other/z.cpp"), {"-DKEPT"}},
    });
    auto gone = project.file_table.intern(Spelling::absolute(tmp.path("src/a.cpp")));
    auto kept = project.file_table.intern(Spelling::absolute(tmp.path("other/z.cpp")));
    llvm::SmallVector<Fid> members;
    for(auto name: {"src/b_new.cpp", "src/c_new.cpp"}) {
        tmp.touch(name, "");
        members.push_back(project.file_table.intern(Spelling::absolute(tmp.path(name))));
        ZASSERT(project.record_provisional(members.back()));
    }
    project.update_members({});
    for(auto member: members) {
        ZASSERT(project.candidates(member).front().from() == gone);
    }

    entries({
        {tmp.root, tmp.path("other/z.cpp"), {"-DKEPT"}}
    });
    project.update_members({.removed = {gone}});
    for(auto member: members) {
        auto commands = project.candidates(member);
        ZASSERT(commands.size() == 1u);
        ZEXPECT(commands.front().source == CommandSource::Borrowed);
        ZEXPECT(commands.front().rules_from == llvm::SmallVector<Candidate::Origin, 2>{{kept}});
        ZEXPECT(commands.front().base == project.entries(kept).front().command);
    }
};

ZEST_CASE(BuiltinHostStaysFallback) {
    /// No database and no rule: a recorded source compiles under the
    /// builtin command, and so does the header it includes, in its context.
    /// No build chose that command's compiler: one that cannot be queried
    /// is no failure to report.
    TempDir tmp;
    tmp.touch("lib/main.cpp", "#include \"frag.h\"\n");
    tmp.touch("lib/frag.h", "");
    tmp.mkdir("nowhere");
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    finish_settings(project);
    // Before any query runs: the toolchain keeps what its queries found.
    ScopedEnv no_compilers("PATH", tmp.path("nowhere"));
    auto host = project.file_table.intern(Spelling::absolute(tmp.path("lib/main.cpp")));
    auto header = project.file_table.intern(Spelling::absolute(tmp.path("lib/frag.h")));
    ZASSERT(project.record_provisional(host));
    project.update_members({});
    ZASSERT(project.candidates(host).front().source == CommandSource::Fallback);

    auto selection = project.select_command(header);
    ZEXPECT(selection.host == host);
    ZEXPECT(selection.candidate.source == CommandSource::Fallback);
    ZEXPECT(selection.candidate.from() == host);
    ZEXPECT(selection.ref.source == CommandSource::Fallback);
    ZEXPECT(project.render(selection.ref).query_failure.empty());
    auto chosen = selection.ref;
    chosen.source = CommandSource::Database;
    ZEXPECT(!project.render(chosen).query_failure.empty());
};

ZEST_CASE(ChainsFollowTree) {
    /// The unit enters `bar.h` through `foo.h`; its own include of it
    /// comes later and finds the guard: the chain is the one the compile
    /// took, not the shortest.
    TreeProject p;
    llvm::StringRef main_text = "#include \"foo.h\"\n#include \"bar.h\"\n";
    llvm::StringRef foo_text = "#pragma once\n#include \"bar.h\"\n";
    llvm::StringRef bar_text = "#pragma once\nint b;\n";
    auto main = p.write("main.cpp", main_text);
    auto foo = p.write("foo.h", foo_text);
    auto bar = p.write("bar.h", bar_text);
    p.project.dep_graph.set_includes(main, 0, {{foo}, {bar}});
    p.project.dep_graph.set_includes(foo, 0, {{bar}});
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(foo, foo_text), .line = 1},
        {.file = p.version(bar, bar_text), .parent = 0, .line = 2},
        {.file = p.version(bar, bar_text), .line = 2, .skipped = true},
    };
    p.index(main, std::move(manifest));

    auto host = p.host(bar);
    ZASSERT(host);
    ZEXPECT(host->chain == std::vector<Fid>{main, foo, bar});
    ZEXPECT(host->lines == llvm::SmallVector<std::uint32_t>{1, 2});
    ZEXPECT(p.project.count_occurrences(main, bar) == 1u);
};

ZEST_CASE(TreeRulesOutHost) {
    /// The scan resolved `shared.h`'s include under b.cpp's directories;
    /// a.cpp's compile enters another `config.h`, so it lends no context.
    TreeProject p;
    llvm::StringRef a_text = "#include \"shared.h\"\n";
    llvm::StringRef shared_text = "#pragma once\n#include <config.h>\n";
    auto a = p.write("a.cpp", a_text);
    auto b = p.write("b.cpp", "#include \"shared.h\"\n");
    auto shared = p.write("common/shared.h", shared_text);
    auto config_a = p.write("config_a/config.h", "");
    auto config_b = p.write("config_b/config.h", "");
    p.project.dep_graph.set_includes(a, 0, {{shared}});
    p.project.dep_graph.set_includes(b, 0, {{shared}});
    p.project.dep_graph.set_includes(shared, 0, {{config_b}});
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(a, a_text)};
    manifest.nodes = {
        {.file = p.version(shared, shared_text), .line = 1},
        {.file = p.version(config_a, ""), .parent = 0, .line = 2},
    };
    p.index(a, std::move(manifest));

    ZEXPECT(p.project.count_occurrences(a, config_b) == 0u);
    /// b.cpp's compile may enter it: the search waits for its tree.
    auto search = p.project.find_ranked_host(config_b);
    ZASSERT(search.missing);
    ZEXPECT(search.missing->key.first == b);
    llvm::StringRef b_text = "#include \"shared.h\"\n";
    p.project.hosting.trees.commit(
        p.tree(b).key,
        {
            .root = VersionID{p.version(b, b_text)},
            .nodes =
                {
                              {.file = p.version(shared, shared_text), .line = 1},
                              {.file = p.version(config_b, ""), .parent = 0, .line = 2},
                              }
    },
        {});
    auto host = p.host(config_b);
    ZASSERT(host);
    ZEXPECT(host->file == b);
    ZEXPECT(host->lines == llvm::SmallVector<std::uint32_t>{1, 2});

    /// Once shared.h changes, the tree confirms nothing on its way.
    p.write("common/shared.h", "#pragma once\n#include <config.h>\nint more;\n");
    p.project.file_table.disk.end_turn();
    ZEXPECT(!p.chains(a, config_b).has_value());
};

ZEST_CASE(ChainsInCompileOrder) {
    /// Node numbers follow includers, not the compile: a later directive
    /// of the unit numbered before a nested one still comes after it.
    TreeProject p;
    llvm::StringRef main_text = "#include \"mid.h\"\n#define AGAIN\n#include \"list.def\"\n";
    llvm::StringRef mid_text = "#include \"list.def\"\n";
    auto main = p.write("main.cpp", main_text);
    auto mid = p.write("mid.h", mid_text);
    auto list = p.write("list.def", "X(a)\n");

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(list, "X(a)\n"), .line = 3},
        {.file = p.version(mid, mid_text), .line = 1},
        {.file = p.version(list, "X(a)\n"), .parent = 1, .line = 1},
    };
    p.index(main, std::move(manifest));

    auto found = p.chains(main, list);
    ZASSERT(found);
    ZASSERT(found->size() == 2u);
    ZEXPECT((*found)[0].lines == llvm::SmallVector<std::uint32_t>{1, 1});
    ZEXPECT((*found)[1].lines == llvm::SmallVector<std::uint32_t>{3});
};

ZEST_CASE(ForcedIncludeEnters) {
    /// The compile enters the header through a file its command forces in,
    /// ahead of the unit's own include of it: the chain starts there.
    TreeProject p;
    llvm::StringRef main_text = R"(#include "t.h")";
    llvm::StringRef common_text = R"(#pragma once
#include "t.h")";
    auto main = p.write("main.cpp", main_text);
    auto common = p.write("common.h", common_text);
    auto t = p.write("t.h", "#pragma once\n");
    p.project.dep_graph.set_includes(main, 0, {{t}});
    p.project.dep_graph.set_includes(common, 0, {{t}});
    p.project.dep_graph.add_forced_include(main, common);
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(common, common_text), .line = 300},
        {.file = p.version(t, "#pragma once\n"), .parent = 0, .line = 2},
        {.file = p.version(t, "#pragma once\n"), .line = 1, .skipped = true},
    };
    p.index(main, std::move(manifest));

    auto found = p.chains(main, t);
    ZASSERT(found);
    ZASSERT(found->size() == 1u);
    ZEXPECT(found->front().chain == std::vector<Fid>{common, t});
    ZEXPECT(found->front().lines == llvm::SmallVector<std::uint32_t>{2});
};

ZEST_CASE(PrecompiledHeaderHidesWay) {
    /// The forced file is a precompiled header's: the compile took it, a.h
    /// and t.h from the PCH, and the manifest's tree shows only the unit's
    /// include of a.h, skipped. It cannot tell; a preprocess run, which
    /// reads the forced file as text, does.
    TreeProject p;
    llvm::StringRef main_text = R"(#include "a.h")";
    llvm::StringRef a_text = R"(#pragma once
#include "t.h")";
    auto main = p.write("main.cpp", main_text);
    auto pch = p.write("pch.h", R"(#include "a.h")");
    auto a = p.write("a.h", a_text);
    auto t = p.write("t.h", "#pragma once\n");
    p.project.dep_graph.set_includes(main, 0, {{a}});
    p.project.dep_graph.set_includes(pch, 0, {{a}});
    p.project.dep_graph.set_includes(a, 0, {{t}});
    p.project.dep_graph.add_forced_include(main, pch);
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(a, a_text), .line = 1, .skipped = true},
    };
    p.index(main, std::move(manifest));

    ZEXPECT(!p.chains(main, t).has_value());
    p.project.hosting.trees.commit(
        p.tree(main).key,
        {
            .root = VersionID{p.version(main, main_text)},
            .nodes =
                {
                              {.file = p.version(pch, R"(#include "a.h")"), .line = 300},
                              {.file = p.version(a, a_text), .parent = 0, .line = 1},
                              {.file = p.version(t, "#pragma once\n"), .parent = 1, .line = 2},
                              {.file = p.version(a, a_text), .line = 1, .skipped = true},
                              }
    },
        {});
    auto host = p.host(t);
    ZASSERT(host);
    ZEXPECT(host->file == main);
    ZEXPECT(host->chain == std::vector<Fid>{pch, a, t});
    ZEXPECT(host->lines == llvm::SmallVector<std::uint32_t>{1, 2});
};

ZEST_CASE(ForcedOnlyHost) {
    /// No unit includes t.h; the command of main.cpp forces in pch.h,
    /// which does: main.cpp hosts it, and pch.h itself, once its tree says
    /// so.
    TreeProject p;
    llvm::StringRef main_text = "int x;\n";
    llvm::StringRef pch_text = R"(#include "t.h")";
    auto main = p.write("main.cpp", main_text);
    auto pch = p.write("pch.h", pch_text);
    auto t = p.write("t.h", "#pragma once\n");
    p.project.dep_graph.set_includes(pch, 0, {{t}});
    p.project.dep_graph.add_forced_include(main, pch);
    p.project.dep_graph.build_reverse_map();

    ZEXPECT(!p.host(t).has_value());
    ZEXPECT(!p.project.count_occurrences(main, t).has_value());
    p.project.hosting.trees.commit(
        p.tree(main).key,
        {
            .root = VersionID{p.version(main, main_text)},
            .nodes =
                {
                              {.file = p.version(pch, pch_text), .line = 1},
                              {.file = p.version(t, "#pragma once\n"), .parent = 0, .line = 1},
                              }
    },
        {});
    auto host = p.host(t);
    ZASSERT(host);
    ZEXPECT(host->chain == std::vector<Fid>{pch, t});
    ZEXPECT(host->lines == llvm::SmallVector<std::uint32_t>{1});
    ZEXPECT(p.project.count_occurrences(main, t) == 1u);
    host = p.host(pch);
    ZASSERT(host);
    ZEXPECT(host->chain == std::vector<Fid>{pch});
    ZEXPECT(p.project.count_occurrences(main, pch) == 1u);
};

ZEST_CASE(ForcedGainsInclude) {
    /// The forced file gained the include of t.h since the tree was taken:
    /// the tree tells nothing about t.h, and the search waits for a new one.
    TreeProject p;
    llvm::StringRef main_text = "int x;\n";
    llvm::StringRef old_text = "#pragma once\n";
    auto main = p.write("main.cpp", main_text);
    auto old_version = p.version(p.write("prefix.h", old_text), old_text);
    auto prefix = p.write("prefix.h", R"(#pragma once
#include "t.h")");
    auto t = p.write("t.h", "#pragma once\n");
    p.project.dep_graph.set_includes(prefix, 0, {{t}});
    p.project.dep_graph.add_forced_include(main, prefix);
    p.project.dep_graph.build_reverse_map();
    p.project.file_table.disk.end_turn();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = old_version, .line = 300},
    };
    p.index(main, std::move(manifest));

    ZEXPECT(!p.chains(main, t).has_value());
    auto search = p.project.find_ranked_host(t);
    ZASSERT(search.missing);
    ZEXPECT(search.missing->key.first == main);
};

ZEST_CASE(SkippedAloneRulesOut) {
    /// No precompiled header: b.h, skipped and never entered, shares a.h's
    /// guard, and the unit never compiles its text.
    TreeProject p;
    llvm::StringRef main_text = R"(#include "a.h"
#include "b.h")";
    llvm::StringRef a_text = "#ifndef UTIL_H\n#define UTIL_H\n#endif\n";
    llvm::StringRef b_text = "#ifndef UTIL_H\n#define UTIL_H\nint b;\n#endif\n";
    auto main = p.write("main.cpp", main_text);
    auto a = p.write("a.h", a_text);
    auto b = p.write("b.h", b_text);
    p.project.dep_graph.set_includes(main, 0, {{a}, {b}});
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(a, a_text), .line = 1},
        {.file = p.version(b, b_text), .line = 2, .skipped = true},
    };
    p.index(main, std::move(manifest));

    ZEXPECT(!p.host(b).has_value());
};

ZEST_CASE(ContributorHosts) {
    /// A unit whose indexed compile gave the header entries hosts it though
    /// the scan reached the header under another configuration.
    TreeProject p;
    llvm::StringRef b_text = "#include <config.h>\n";
    auto b = p.write("b.cpp", b_text);
    auto config_b = p.write("config_b/config.h", "");
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(b, b_text)};
    manifest.nodes = {
        {.file = p.version(config_b, ""), .line = 1}
    };
    manifest.contributions = {
        {VersionID{p.version(config_b, "")}, 1}
    };
    p.index(b, std::move(manifest));

    auto host = p.host(config_b);
    ZASSERT(host);
    ZEXPECT(host->file == b);
    ZEXPECT(host->lines == llvm::SmallVector<std::uint32_t>{1});
};

ZEST_CASE(OtherCommandTreeWaits) {
    /// The unit's command changed since its index was built: the manifest's
    /// tree is the old command's, and the search waits for a preprocess
    /// run's.
    TreeProject p;
    llvm::StringRef main_text = "#include \"bar.h\"\n";
    auto main = p.write("main.cpp", main_text);
    auto bar = p.write("bar.h", "int b;\n");
    p.project.dep_graph.set_includes(main, 0, {{bar}});
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(bar, "int b;\n"), .line = 1},
    };
    p.index(main, manifest);
    ZEXPECT(p.chains(main, bar).has_value());

    manifest.command = p.project.command_identity(main) + 1;
    p.project.index.apply_manifest(main, std::move(manifest));
    ZEXPECT(!p.chains(main, bar).has_value());
};

ZEST_CASE(StaleTreeWaits) {
    /// A file on the way changed since the manifest's tree was taken: the
    /// search waits for a preprocess run's.
    TreeProject p;
    llvm::StringRef main_text = "#include \"foo.h\"\n#include \"bar.h\"\n";
    auto main = p.write("main.cpp", main_text);
    auto foo = p.write("foo.h", "#pragma once\n");
    auto bar = p.write("bar.h", "int b;\n");
    p.project.dep_graph.set_includes(main, 0, {{foo}, {bar}});
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(foo, "#pragma once\n#include \"bar.h\"\n"), .line = 1},
        {.file = p.version(bar, "int b;\n"), .parent = 0, .line = 2},
    };
    p.index(main, std::move(manifest));

    ZEXPECT(!p.chains(main, bar).has_value());
    auto search = p.project.find_ranked_host(bar);
    ZASSERT(search.missing);
    ZEXPECT(search.missing->key.first == main);
};

ZEST_CASE(AppearedFileWaits) {
    /// The tree was taken while part.cpp was missing, so its compile
    /// entered nothing there; once the file exists the tree cannot tell.
    TreeProject p;
    llvm::StringRef unity_text = "#define UNITY\n#include \"part.cpp\"\n";
    auto unity = p.write("unity.cpp", unity_text);
    auto part = p.project.file_table.intern(Spelling::absolute(p.tmp.path("part.cpp")));
    auto root = VersionID{p.version(unity, unity_text)};
    std::vector<VersionID> absent{p.project.file_table.intern_version(part, 0)};

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = root;
    manifest.absent = absent;
    p.index(unity, std::move(manifest));
    auto before = p.chains(unity, part);
    ZASSERT(before);
    ZEXPECT(before->empty());

    p.write("part.cpp", "int part;\n");
    p.project.file_table.disk.end_turn();
    p.project.dep_graph.set_includes(unity, 0, {{part}});
    p.project.dep_graph.build_reverse_map();
    ZEXPECT(!p.chains(unity, part).has_value());

    /// A preprocess run's tree the same: its inputs name the place.
    p.project.index.remove_manifest(unity);
    p.project.hosting.trees.commit(p.tree(unity).key,
                                   {
                                       .root = root
    },
                                   {{.file = part, .absent = true}});
    ZEXPECT(!p.chains(unity, part).has_value());
};

ZEST_CASE(RepeatedHeaderChangeStales) {
    /// The header's guard decided its second include: once the header
    /// changes the tree cannot tell; a header included once keeps it.
    TreeProject p;
    llvm::StringRef main_text = "#include \"t.h\"\n#include \"t.h\"\n#include \"u.h\"\n";
    auto main = p.write("main.cpp", main_text);
    auto t = p.write("t.h", "int t;\n");
    auto u = p.write("u.h", "int u;\n");
    p.project.dep_graph.set_includes(main, 0, {{t}, {t}, {u}});
    p.project.dep_graph.build_reverse_map();

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(t, "#pragma once\nint t;\n"), .line = 1},
        {.file = p.version(t, "#pragma once\nint t;\n"), .line = 2, .skipped = true},
        {.file = p.version(u, "#pragma once\nint u;\n"), .line = 3},
    };
    p.index(main, std::move(manifest));

    ZEXPECT(!p.chains(main, t).has_value());
    auto once = p.chains(main, u);
    ZASSERT(once);
    ZEXPECT(once->size() == 1u);
};

ZEST_CASE(HeaderTextKeepsTree) {
    /// A preprocess run's tree holds for a header whatever the header's own
    /// text, as the index's does: it moves nothing above the header.
    TreeProject p;
    llvm::StringRef main_text = "#include \"h.h\"\n";
    auto main = p.write("main.cpp", main_text);
    auto header = p.write("h.h", "int h;\n");
    p.project.dep_graph.set_includes(main, 0, {{header}});
    p.project.dep_graph.build_reverse_map();
    auto root = VersionID{p.version(main, main_text)};
    auto entered = VersionID{p.version(header, "int h;\n")};
    p.project.hosting.trees.commit(
        p.tree(main).key,
        {
            .root = root,
            .nodes = {{.file = entered.raw, .line = 1}},
    },
        {{.file = main, .version = root}, {.file = header, .version = entered}});

    p.write("h.h", "int h = 1;\n");
    p.project.file_table.disk.end_turn();
    auto chains = p.chains(main, header);
    ZASSERT(chains);
    ZEXPECT(chains->size() == 1u);
};

ZEST_CASE(RankingSeesContributor) {
    /// A unit indexed after the ranking was taken names the header in its
    /// entries: the ranking read the index's manifests, and takes it in.
    TreeProject p;
    llvm::StringRef b_text = "#include <config.h>\n";
    auto a = p.write("a.cpp", "#include \"config.h\"\n");
    auto b = p.write("b.cpp", b_text);
    auto header = p.write("config.h", "");
    p.project.dep_graph.set_includes(a, 0, {{header}});
    p.project.dep_graph.build_reverse_map();
    ZEXPECT(p.project.ranked_hosts(header) == llvm::SmallVector<Fid>{a});

    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(b, b_text)};
    manifest.contributions = {
        {VersionID{p.version(header, "")}, 1}
    };
    p.index(b, std::move(manifest));
    ZEXPECT(p.project.ranked_hosts(header) == (llvm::SmallVector<Fid>{a, b}));
};

ZEST_CASE(TreeFollowsItsInputs) {
    /// A preprocess run's tree serves the command it ran under while what
    /// it read holds: a file it read changing, or another command, wants a
    /// run of its own.
    TreeProject p;
    llvm::StringRef main_text = "#include \"a.h\"\n";
    auto main = p.write("main.cpp", main_text);
    auto a = p.write("a.h", "#pragma once\n");
    auto other = p.write("other.h", "int x;\n");
    p.project.dep_graph.set_includes(main, 0, {{a}});
    p.project.dep_graph.build_reverse_map();

    auto request = p.tree(main);
    auto key = request.key;
    p.project.hosting.trees.commit(key,
                                   {.root = VersionID{p.version(main, main_text)},
                                    .nodes = {{.file = p.version(a, "#pragma once\n"), .line = 1}}},
                                   {*current_input(p.project.file_table, other)});
    ZEXPECT(p.chains(main, a)->size() == 1u);
    request.key.second += 1;
    ZEXPECT(!p.project.include_chains(request, a).has_value());

    p.write("other.h", "int y;\n");
    p.project.file_table.disk.end_turn();
    ZEXPECT(!p.chains(main, a).has_value());
};

ZEST_CASE(FailedTreeHostsNothing) {
    /// A unit whose command cannot preprocess it hosts nothing, and the
    /// search goes on past it, until the unit changes.
    TreeProject p;
    auto a = p.write("a.cpp", "#include \"t.h\"\n");
    auto b = p.write("b.cpp", "#include \"t.h\"\n");
    auto t = p.write("t.h", "");
    p.project.dep_graph.set_includes(a, 0, {{t}});
    p.project.dep_graph.set_includes(b, 0, {{t}});
    p.project.dep_graph.build_reverse_map();

    p.project.commit_failed_tree(p.tree(a));
    ZEXPECT(p.chains(a, t)->empty());
    auto search = p.project.find_ranked_host(t);
    ZASSERT(search.missing);
    ZEXPECT(search.missing->key.first == b);

    p.write("a.cpp", "#include \"t.h\"\nint a;\n");
    p.project.file_table.disk.end_turn();
    ZEXPECT(!p.chains(a, t).has_value());
};

ZEST_CASE(SelfContainmentFollowsInputs) {
    /// A self-containment check's result holds while what its compile read
    /// holds, and the header's text: for an open header, whose buffer moves
    /// with every keystroke, its disk content.
    TreeProject p;
    auto header = p.write("t.h", "Widget w;\n");
    auto dep = p.write("dep.h", "struct Widget;\n");
    auto& files = p.project.file_table;
    SelfContainmentKey key{header, 7};
    ZEXPECT(!p.project.self_contained(key, false).has_value());

    // The result changes what the listing folds: one taken before is stale.
    auto epoch = p.project.context_epoch();
    p.project.commit_self_containment(key,
                                      false,
                                      current_input(files, header)->version,
                                      {*current_input(files, dep)});
    ZEXPECT(p.project.context_epoch() != epoch);
    ZEXPECT(p.project.self_contained(key, false) == false);
    ZEXPECT(p.project.self_contained(key, true) == false);
    ZEXPECT(!p.project.self_contained({header, 8}, false).has_value());

    // A check of a buffer the disk does not hold: the editor takes it, a
    // reader of the disk does not.
    SelfContainmentKey buffer{header, 9};
    p.project.commit_self_containment(buffer,
                                      true,
                                      files.intern_version(header, 42),
                                      {*current_input(files, dep)});
    ZEXPECT(p.project.self_contained(buffer, true) == true);
    ZEXPECT(!p.project.self_contained(buffer, false).has_value());

    p.write("t.h", "Widget w2;\n");
    files.disk.end_turn();
    ZEXPECT(!p.project.self_contained(key, false).has_value());
    ZEXPECT(!p.project.self_contained(key, true).has_value());
    ZEXPECT(!p.project.self_contained(buffer, true).has_value());

    SelfContainmentKey other{header, 10};
    p.project.commit_self_containment(other,
                                      true,
                                      current_input(files, header)->version,
                                      {*current_input(files, dep)});
    p.write("dep.h", "struct Widget {};\n");
    files.disk.end_turn();
    ZEXPECT(!p.project.self_contained(other, true).has_value());
};

ZEST_CASE(UnmatchedContextKeepsHost) {
    /// A header needing its includer's context that the synthesis cannot
    /// follow compiles under its host's command without it, not under a
    /// command borrowed elsewhere.
    TreeProject p;
    llvm::StringRef main_text = "int x;\n";
    auto main = p.write("main.cpp", main_text);
    auto t = p.write("t.h", "int t;\n");
    p.project.dep_graph.set_includes(main, 0, {{t}});
    p.project.dep_graph.build_reverse_map();
    index::TUManifest manifest;
    manifest.built_at = 1;
    manifest.tu_version = VersionID{p.version(main, main_text)};
    manifest.nodes = {
        {.file = p.version(t, "int t;\n"), .line = 1},
    };
    p.index(main, std::move(manifest));

    auto host_command = p.project.apply_rules(
        t,
        p.project.candidates(main).front().passed_on(main, CommandSource::Host));
    auto version = current_input(p.project.file_table, t)->version;
    p.project.hosting.self_containment.commit(
        {t, p.project.commands.command_hash(host_command.command)},
        {.self_contained = false, .text = version, .disk = version},
        {});

    auto resolution = p.project.resolve_command(t);
    ZEXPECT(resolution.ref.source == CommandSource::Host);
    ZEXPECT(resolution.unmatched_host == main);
    ZEXPECT(resolution.synthesized == nullptr);
};

ZEST_CASE(FailedContextRemembered) {
    /// A chain the synthesis cannot follow is remembered as such while its
    /// files hold, and synthesized again once one changes.
    TreeProject p;
    auto main = p.write("main.cpp", "int x;\n");
    auto t = p.write("t.h", "int t;\n");
    Host host{
        .file = main,
        .chain = {main, t},
        .lines = {1},
        .macro_braces = {0},
    };
    auto command = p.tree(main).command;
    auto failed = p.project.synthesize(t, host, command);
    ZEXPECT(failed.result.synthesized == nullptr);
    ZEXPECT(ranges::contains(failed.inputs, main, &Input::file));

    p.write("main.cpp", "#include \"t.h\"\n");
    p.project.file_table.disk.end_turn();
    auto context = p.project.synthesize(t, host, command);
    ZEXPECT(context.result.synthesized != nullptr);
};

ZEST_CASE(MultiSpellingHostFindsSecondEntryAndSynthesizesFromOwnDir) {
    /// A host listed under link/a.cc and real/a.cc with identical flags:
    /// real/macros.h is only included by the second entry (real/a.cc), and
    /// common.h included after "macros.h" synthesizes against the chosen
    /// entry's directory.
    TempDir tmp;
    tmp.touch("link/macros.h", "#define WHICH 1\n");
    tmp.touch("real/macros.h", "#define WHICH 2\n");
    tmp.touch("common.h", "int value = WHICH;\n");
    tmp.touch("real/a.cc", "#include \"macros.h\"\n#include \"../common.h\"\n");
    ZASSERT(!fs::create_symlink(tmp.path("real/a.cc"), tmp.path("link/a.cc")));
    tmp.touch("compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("link/a.cc"), {"-std=c++20"}},
                  {tmp.root, tmp.path("real/a.cc"), {"-std=c++20"}},
    }));

    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    project.commands.set_project_root(project.root);
    skip_toolchain_query(project);
    ZASSERT(project.cdb.load(tmp.path("compile_commands.json")));
    project.rebuild_dependency_graph();

    auto a = files.intern(Spelling::absolute(tmp.path("real/a.cc")));
    auto link_macros = files.intern(Spelling::absolute(tmp.path("link/macros.h")));
    auto real_macros = files.intern(Spelling::absolute(tmp.path("real/macros.h")));
    auto common = files.intern(Spelling::absolute(tmp.path("common.h")));

    // Take both include trees as resolve_with_trees would.
    auto [res_real] =
        async::run(project.resolve_with_trees(real_macros, [] { return CommandRequest{}; }));
    ZEXPECT(res_real->host == a);
    ZEXPECT(res_real->host_spelling.empty());

    auto [res_link] =
        async::run(project.resolve_with_trees(link_macros, [] { return CommandRequest{}; }));
    ZEXPECT(res_link->host == a);
    ZEXPECT(res_link->host_spelling == Spelling::absolute(tmp.path("link/a.cc")).str());

    // list_contexts on real/macros.h lists only real/a.cc (link/a.cc never enters it).
    auto real_contexts = project.list_contexts(real_macros);
    ZASSERT(real_contexts.size() == 1u);
    ZEXPECT(real_contexts[0].label == "real/a.cc");

    // Synthesizing common.h under each entry resolves "macros.h" from that entry's dir.
    auto common_contexts = project.list_contexts(common);
    ZASSERT(common_contexts.size() == 2u);
    ContextChoice choose_link{.host = a, .base = *common_contexts[0].command_hash};
    ContextChoice choose_real{.host = a, .base = *common_contexts[1].command_hash};
    auto [in_link] = async::run(
        project.resolve_with_trees(common, [&] { return CommandRequest{.choice = &choose_link}; }));
    auto [in_real] = async::run(
        project.resolve_with_trees(common, [&] { return CommandRequest{.choice = &choose_real}; }));
    ZASSERT(in_link->synthesized);
    ZASSERT(in_real->synthesized);
    ZEXPECT(in_link->synthesized->prefix != in_real->synthesized->prefix);
    auto in_dir = [](const SynthesizedContext& ctx, llvm::StringRef dir) {
        return ranges::any_of(ctx.files, [&](const SynthesizedFile& f) {
            return llvm::StringRef(f.path).contains(dir);
        });
    };
    ZEXPECT(in_dir(*in_link->synthesized, "/link/"));
    ZEXPECT(in_dir(*in_real->synthesized, "/real/"));
};

};  // ZEST_SUITE(Hosting)

}  // namespace

}  // namespace clice::testing
