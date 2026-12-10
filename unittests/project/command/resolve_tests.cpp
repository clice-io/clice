module clice;

import :command.table;
import :project.command;
import :project.graph.pch;
import :project.graph.pcm;
import :project.project;
import :syntax.lexer;
import :syntax.source_text;
import :unittests.utils;
import :unittests.utils.cdb_helper;
import :unittests.utils.project_fixture;
import :unittests.utils.temp_dir;

namespace clice::testing {
namespace {

/// The file's resolution once the include trees its host search misses are
/// taken.
Resolution resolve_taking_trees(Project& project, Fid file, CommandRequest request = {}) {
    auto [resolution] = async::run(project.resolve_with_trees(file, [&] { return request; }));
    return std::move(*resolution);
}

ZEST_SUITE(ResolveCommand) {

ZEST_CASE(DefaultSourceKeepsCommand) {
    /// A unity build under a default command: main.cpp includes part.cpp
    /// and part.h. The included source is a unit of its own and keeps the
    /// default command the index compiles it with; the header borrows
    /// main.cpp's.
    TempDir tmp;
    tmp.touch("src/main.cpp", R"(#include "part.cpp"
#include "part.h")");
    tmp.touch("src/part.cpp", "");
    tmp.touch("src/part.h", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"src/**"}, .default_command = std::string("clang++ -DDEFAULTED")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    finish_settings(project);

    auto main = project.file_table.intern(Spelling::absolute(tmp.path("src/main.cpp")));
    auto part = project.file_table.intern(Spelling::absolute(tmp.path("src/part.cpp")));
    auto header = project.file_table.intern(Spelling::absolute(tmp.path("src/part.h")));
    project.dep_graph.set_includes(main, 0, {{part}, {header}});
    project.dep_graph.build_reverse_map();

    auto part_resolution = project.resolve_command(part);
    ZEXPECT(part_resolution.ref.source == CommandSource::Default);
    ZEXPECT(ranges::any_of(part_resolution.arguments,
                           [](llvm::StringRef arg) { return arg.contains("DEFAULTED"); }));
    auto header_resolution = resolve_taking_trees(project, header);
    ZEXPECT(header_resolution.ref.source == CommandSource::Host);
    ZEXPECT(header_resolution.host == main);
}

ZEST_CASE(ExtrasReachBorrowedHeader) {
    /// A lint run's extra args join the command a header borrows from its
    /// host, as they join the host's own.
    TempDir tmp;
    tmp.touch("src/main.cpp", R"(#include "part.h")");
    tmp.touch("src/part.h", "");
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(
        Rule{.patterns = {"src/**"}, .default_command = std::string("clang++")});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    finish_settings(project);

    auto main = project.file_table.intern(Spelling::absolute(tmp.path("src/main.cpp")));
    auto header = project.file_table.intern(Spelling::absolute(tmp.path("src/part.h")));
    project.dep_graph.set_includes(main, 0, {{header}});
    project.dep_graph.build_reverse_map();

    std::vector<std::string> extras{"-DLINT_EXTRA"};
    CommandRequest request{.extra = {.append = extras}};
    auto has_extra = [](llvm::ArrayRef<std::string> arguments) {
        return ranges::any_of(arguments,
                              [](llvm::StringRef arg) { return arg.contains("LINT_EXTRA"); });
    };
    auto main_resolution = resolve_taking_trees(project, main, request);
    ZEXPECT(main_resolution.ref.source == CommandSource::Default);
    ZEXPECT(has_extra(main_resolution.arguments));
    auto header_resolution = resolve_taking_trees(project, header, request);
    ZEXPECT(header_resolution.ref.source == CommandSource::Host);
    ZEXPECT(has_extra(header_resolution.arguments));
}

ZEST_CASE(TreeSkipsFirstHost) {
    /// The scan resolved shared.h's include under b.cpp's directories;
    /// a.cpp ranks first, but under its directories the include reaches
    /// another config.h. The search waits for a.cpp's include tree, which
    /// rules it out, and b.cpp's compile enters the header.
    TempDir tmp;
    tmp.touch("common/shared.h", "#pragma once\n#include <config.h>\n");
    tmp.touch("config_a/config.h", "#pragma once\n");
    tmp.touch("config_b/config.h", "#pragma once\n");
    tmp.touch("a.cpp", "#include \"shared.h\"\n");
    tmp.touch("b.cpp", "#include \"shared.h\"\n");
    tmp.touch("build/compile_commands.json",
              build_cdb_json({
                  {tmp.root, tmp.path("b.cpp"), {"-Iconfig_b", "-Icommon"}},
                  {tmp.root, tmp.path("a.cpp"), {"-Iconfig_a", "-Icommon"}},
    }));
    FileTable files;
    Project project{files};
    project.settings.rules.push_back(Rule{.compile_commands = {"build"}});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    finish_settings(project);
    for(auto source: project.rules.declared_databases()) {
        project.cdb.load(source);
    }
    project.rebuild_dependency_graph();

    auto header = project.file_table.intern(Spelling::absolute(tmp.path("config_b/config.h")));
    auto a = project.file_table.intern(Spelling::absolute(tmp.path("a.cpp")));
    auto b = project.file_table.intern(Spelling::absolute(tmp.path("b.cpp")));
    auto waiting = project.resolve_command(header);
    ZASSERT(waiting.missing_tree);
    ZEXPECT(waiting.missing_tree->key.first == a);
    // Meanwhile the header stands on a.cpp's command, a.cpp its host.
    ZEXPECT(waiting.host == a);
    ZEXPECT(waiting.ref.source == CommandSource::Host);
    ZEXPECT(ranges::any_of(waiting.arguments,
                           [](llvm::StringRef argument) { return argument.contains("config_a"); }));
    auto resolution = resolve_taking_trees(project, header);
    ZEXPECT(!resolution.missing_tree);
    ZEXPECT(resolution.host == b);
}

ZEST_CASE(ForcedChainDropsIncludes) {
    /// main.cpp's command forces in config.h, pch.h, later.h and config.h
    /// again; pch.h and later.h both include part.h, which part.h's compile
    /// enters through pch.h, the first. Its command keeps what comes before
    /// pch.h alone; a context replaces pch.h by its text before the
    /// include. pch.h itself keeps config.h alone. later.h is named before
    /// the scan, so the order the command forces them in decides, not the
    /// order files were named in.
    TempDir tmp;
    tmp.touch("config.h", "#pragma once\n");
    tmp.touch("pch.h", R"(#pragma once
#define FROM_PCH 1
#include "part.h"
)");
    tmp.touch("later.h", R"(#pragma once
#include "part.h"
)");
    tmp.touch("part.h", "#pragma once\n");
    tmp.touch("main.cpp", R"(#include "part.h")");
    tmp.touch("build/compile_commands.json",
              build_cdb_json({
                  {tmp.root,
                   tmp.path("main.cpp"),
                   {"-include",
                    "config.h",
                    "-include",
                    "pch.h",
                    "-include",
                    "later.h",
                    "-include",
                    "config.h"}},
    }));
    FileTable files;
    Project project{files};
    project.file_table.intern(Spelling::absolute(tmp.path("later.h")));
    project.settings.rules.push_back(Rule{.compile_commands = {"build"}});
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    finish_settings(project);
    for(auto source: project.rules.declared_databases()) {
        project.cdb.load(source);
    }
    project.rebuild_dependency_graph();

    auto forced = [&](Fid file) {
        auto resolution = resolve_taking_trees(project, file);
        auto& arguments = resolution.arguments;
        std::vector<std::string> names;
        for(std::size_t i = 0; i + 1 < arguments.size(); i += 1) {
            if(arguments[i] == "-include") {
                names.push_back(arguments[i + 1]);
            }
        }
        return std::pair(std::move(resolution), names);
    };
    auto main = project.file_table.intern(Spelling::absolute(tmp.path("main.cpp")));
    auto pch = project.file_table.intern(Spelling::absolute(tmp.path("pch.h")));
    auto part = project.file_table.intern(Spelling::absolute(tmp.path("part.h")));
    ZEXPECT(forced(main).second ==
            std::vector<std::string>{"config.h", "pch.h", "later.h", "config.h"});
    ZEXPECT(forced(part).second == std::vector<std::string>{"config.h"});
    ZEXPECT(forced(pch).second == std::vector<std::string>{"config.h"});

    // Its self-containment check found it needs its includer's context. The
    // compile that just checked takes its own result, which a change of
    // what the check read may have dropped from the store.
    auto key = forced(part).first.self_containment;
    ZASSERT(key);
    ZEXPECT(!forced(part).first.synthesized);
    ZEXPECT(resolve_taking_trees(project, part, {.self_contained = false}).synthesized != nullptr);
    auto version = current_input(project.file_table, part)->version;
    project.hosting.self_containment.commit(
        *key,
        {.self_contained = false, .text = version, .disk = version},
        {});
    auto [resolution, names] = forced(part);
    ZASSERT(resolution.synthesized);
    ZEXPECT(resolution.forced == pch);
    ZASSERT(names.size() == 2u);
    ZEXPECT(names[0] == "config.h");
    ZEXPECT(names[1] == resolution.synthesized->prefix);
    ZEXPECT(ranges::any_of(resolution.synthesized->files, [](const SynthesizedFile& file) {
        return llvm::StringRef(file.content).contains("FROM_PCH");
    }));
}

ZEST_CASE(DialectFollowsCommand) {
    /// A file is lexed in the dialect of the command it compiles under: a
    /// header in the language and standard of the host it compiles in, the
    /// user's chosen host's when there is one, and a file borrowing a
    /// command in that command's standard.
    TempDir tmp;
    tmp.touch("h.c", "#include \"h.h\"\n");
    tmp.touch("other.cpp", "#include \"h.h\"\n");
    tmp.touch("h.h", "");
    tmp.touch("alone/x.cpp", "");
    tmp.touch("alone/x.h", "");
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    finish_settings(project);
    auto add = [&](llvm::StringRef command, llvm::StringRef file) {
        auto line = std::format("{} -c {}", command, tmp.path(file));
        return project.cdb.add_command(tmp.root, tmp.path(file), llvm::StringRef(line))->file;
    };
    auto c_host = add("clang -std=c11", "h.c");
    auto cxx_host = add("clang++ -std=c++17", "other.cpp");
    add("clang++ -std=c++14", "alone/x.cpp");
    auto header = project.file_table.intern(Spelling::absolute(tmp.path("h.h")));
    auto borrowing = project.file_table.intern(Spelling::absolute(tmp.path("alone/x.h")));
    project.dep_graph.set_includes(c_host, 0, {{header}});
    project.dep_graph.set_includes(cxx_host, 0, {{header}});
    project.dep_graph.build_reverse_map();

    ZASSERT(project.select_command(header).host == c_host);
    auto& in_c = project.dialect(header);
    ZEXPECT(!bool(in_c.CPlusPlus));
    ZEXPECT((in_c.LangStd == clang::LangStandard::lang_c11));

    ContextChoice choice{.host = cxx_host};
    auto& in_cxx = project.dialect(header, {.choice = &choice});
    ZEXPECT(bool(in_cxx.CPlusPlus));
    ZEXPECT((in_cxx.LangStd == clang::LangStandard::lang_cxx17));

    ZASSERT(project.select_command(borrowing).ref.source == CommandSource::Borrowed);
    auto& borrowed = project.dialect(borrowing);
    ZEXPECT(bool(borrowed.CPlusPlus));
    ZEXPECT((borrowed.LangStd == clang::LangStandard::lang_cxx14));
}

ZEST_CASE(DialectOfLanguage) {
    /// The master lexes a file in the language its command compiles it in,
    /// as the frontend does: Objective-C, Objective-C++ and OpenCL C read
    /// their own keywords.
    TempDir tmp;
    tmp.touch("shape.m", "");
    tmp.touch("shape.mm", "");
    tmp.touch("kernel.cl", "");
    tmp.touch("kernel.clcpp", "");
    FileTable files;
    Project project{files};
    project.root = CanonicalPath(Spelling::absolute(tmp.root));
    finish_settings(project);
    auto add = [&](llvm::StringRef command, llvm::StringRef file) {
        auto line = std::format("{} -c {}", command, tmp.path(file));
        return project.cdb.add_command(tmp.root, tmp.path(file), llvm::StringRef(line))->file;
    };
    auto& objc = project.dialect(add("clang -std=c11", "shape.m"));
    ZEXPECT(bool(objc.ObjC));
    ZEXPECT(!bool(objc.CPlusPlus));
    ZEXPECT((objc.LangStd == clang::LangStandard::lang_c11));
    auto& objcxx = project.dialect(add("clang++", "shape.mm"));
    ZEXPECT(bool(objcxx.ObjC));
    ZEXPECT(bool(objcxx.CPlusPlus));
    auto& opencl = project.dialect(add("clang -cl-std=CL3.0", "kernel.cl"));
    ZEXPECT(bool(opencl.OpenCL));
    ZEXPECT((opencl.LangStd == clang::LangStandard::lang_opencl30));
    ZEXPECT(keyword_kind("__global", keywords(opencl)) != clang::tok::identifier);
    auto& openclcxx = project.dialect(add("clang -cl-std=clc++2021", "kernel.clcpp"));
    ZEXPECT(bool(openclcxx.OpenCLCPlusPlus));
    ZEXPECT((openclcxx.LangStd == clang::LangStandard::lang_openclcpp2021));

    tmp.touch("win.cpp", "");
    tmp.touch("mingw.cpp", "");
    tmp.touch("msvc_no_ext.cpp", "");
    tmp.touch("ms.cpp", "");
    tmp.touch("explicit.cpp", "");
    tmp.touch("disabled.cpp", "");
    tmp.touch("compat_off.cpp", "");
    tmp.touch("compat_no_ext.cpp", "");
    tmp.touch("clang_cl_off.cpp", "");
    auto& win = project.dialect(add("clang++ --target=x86_64-pc-windows-msvc", "win.cpp"));
    ZEXPECT(bool(win.DeclSpecKeyword));
    ZEXPECT(bool(win.MicrosoftExt));
    ZEXPECT(keyword_kind("__declspec", keywords(win)) == clang::tok::kw___declspec);
    auto& mingw = project.dialect(add("clang++ --target=x86_64-w64-mingw32", "mingw.cpp"));
    ZEXPECT(!bool(mingw.DeclSpecKeyword));
    ZEXPECT(!bool(mingw.MicrosoftExt));
    auto& msvc_no_ext = project.dialect(
        add("clang++ --target=x86_64-pc-windows-msvc -fno-ms-extensions", "msvc_no_ext.cpp"));
    ZEXPECT(!bool(msvc_no_ext.DeclSpecKeyword));
    ZEXPECT(!bool(msvc_no_ext.MicrosoftExt));
    auto& ms =
        project.dialect(add("clang++ --target=x86_64-unknown-linux-gnu -fms-extensions", "ms.cpp"));
    ZEXPECT(bool(ms.DeclSpecKeyword));
    ZEXPECT(bool(ms.MicrosoftExt));
    auto& explicit_ds = project.dialect(
        add("clang++ --target=x86_64-unknown-linux-gnu -fdeclspec", "explicit.cpp"));
    ZEXPECT(bool(explicit_ds.DeclSpecKeyword));
    ZEXPECT(!bool(explicit_ds.MicrosoftExt));
    auto& disabled = project.dialect(
        add("clang++ --target=x86_64-unknown-linux-gnu -fms-extensions -fno-declspec",
            "disabled.cpp"));
    ZEXPECT(!bool(disabled.DeclSpecKeyword));
    auto& compat_off = project.dialect(
        add("clang++ --target=x86_64-unknown-linux-gnu -fms-compatibility -fno-ms-compatibility",
            "compat_off.cpp"));
    ZEXPECT(!bool(compat_off.DeclSpecKeyword));
    ZEXPECT(!bool(compat_off.MicrosoftExt));
    auto& compat_no_ext = project.dialect(
        add("clang++ --target=x86_64-unknown-linux-gnu -fms-compatibility -fno-ms-extensions",
            "compat_no_ext.cpp"));
    ZEXPECT(bool(compat_no_ext.DeclSpecKeyword));
    ZEXPECT(bool(compat_no_ext.MicrosoftExt));
    auto& clang_cl_off = project.dialect(add("clang-cl /clang:-fno-declspec", "clang_cl_off.cpp"));
    ZEXPECT(!bool(clang_cl_off.DeclSpecKeyword));
}

ZEST_CASE(IdentityIsEffectiveCommand) {
    /// A unit's index is keyed by the command it compiles under, rules
    /// applied, with the project root written as `${workspace}`: a checkout
    /// moved elsewhere keeps it, another flag a rule appends changes it.
    auto identity = [](TempDir& tmp, std::string flag) {
        tmp.touch("src/main.cpp", "");
        FileTable files;
        Project project{files};
        project.settings.rules.push_back(Rule{
            .patterns = {"${workspace}/src/**"},
            .default_command = std::string("clang++"),
            .append = {std::move(flag)},
        });
        project.root = CanonicalPath(Spelling::absolute(tmp.root));
        project.commands.set_project_root(project.root);
        finish_settings(project);
        auto main = project.file_table.intern(Spelling::absolute(tmp.path("src/main.cpp")));
        return project.command_identity(main);
    };
    TempDir checkout;
    TempDir moved;
    auto at_root = identity(checkout, "-Iinc");
    ZEXPECT(at_root != 0u);
    ZEXPECT(identity(moved, "-Iinc") == at_root);
    auto other = identity(checkout, "-Iother");
    ZEXPECT(other != 0u);
    ZEXPECT(other != at_root);
}

ZEST_CASE(TwoEntrySpellingsIsolateContextAndPCH) {
    /// One file listed under a symlink and its real path with identical flags
    /// lists two distinct contexts, honors preferred_spelling and choice,
    /// scopes path-patterned rule edits to the matching spelling, and produces
    /// distinct PCH keys for each entry's directory.
    TempDir tmp;
    tmp.touch("real/macros.h", "#define WHICH 2\n");
    tmp.touch("link/macros.h", "#define WHICH 1\n");
    tmp.touch("real/a.cc", "#include \"macros.h\"\nint v = WHICH;\n");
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
    project.settings.rules.push_back(Rule{
        .patterns = {"${workspace}/link/**"},
        .append = {"-DONLY_LINK"},
    });
    skip_toolchain_query(project);
    ZASSERT(project.cdb.load(tmp.path("compile_commands.json")));

    auto fid = files.intern(Spelling::absolute(tmp.path("real/a.cc")));
    auto link_spelled = Spelling::absolute(tmp.path("link/a.cc"));
    auto real_spelled = Spelling::absolute(tmp.path("real/a.cc"));

    auto listed = project.list_contexts(fid);
    ZASSERT(listed.size() == 2u);
    ZEXPECT(listed[0].label.contains("link/a.cc"));
    ZEXPECT(listed[1].label == "real/a.cc");
    ZEXPECT(listed[0].command_hash != listed[1].command_hash);

    // Preferred spelling picks the matching entry without an explicit choice.
    auto for_real = project.resolve_command(fid, {.preferred_spelling = real_spelled});
    ZEXPECT(project.input_spelling(for_real.ref) == real_spelled);
    ZEXPECT(!has_arg(
        ranges::to<llvm::SmallVector<const char*>>(
            views::transform(for_real.arguments, [](const std::string& s) { return s.c_str(); })),
        "ONLY_LINK"));
    auto item_real = project.current_context_item(fid, for_real);
    ZASSERT(item_real);
    ZEXPECT(item_real->same_context(listed[1]));

    // Preferred spelling with a safe `..` segment matches the folded entry.
    auto for_real_dotdot = project.resolve_command(
        fid,
        {.preferred_spelling = Spelling::absolute(tmp.path("link/../real/a.cc"))});
    ZEXPECT(project.input_spelling(for_real_dotdot.ref) == real_spelled);
    ZEXPECT(!has_arg(ranges::to<llvm::SmallVector<const char*>>(
                         views::transform(for_real_dotdot.arguments,
                                          [](const std::string& s) { return s.c_str(); })),
                     "ONLY_LINK"));

    // Passing a host candidate on to a header preserves the host entry's
    // spelling for rule matching rather than falling back to FileTable's first
    // spelling.
    auto header = files.intern(Spelling::absolute(tmp.path("common.h")));
    auto cands = project.candidates(fid);
    ZASSERT(cands.size() == 2u);
    auto hosted_link = project.apply_rules(header, cands[0].passed_on(fid, CommandSource::Host));
    auto hosted_real = project.apply_rules(header, cands[1].passed_on(fid, CommandSource::Host));
    ZEXPECT(has_arg(project.commands.render_full(hosted_link.command), "ONLY_LINK"));
    ZEXPECT(!has_arg(project.commands.render_full(hosted_real.command), "ONLY_LINK"));

    // Explicit choice overrides preferred_spelling.
    ContextChoice choose_link{.base = *listed[0].command_hash};
    ZEXPECT(project.choice_holds(fid, choose_link));
    auto for_link =
        project.resolve_command(fid, {.choice = &choose_link, .preferred_spelling = real_spelled});
    ZEXPECT(project.input_spelling(for_link.ref) == link_spelled);
    ZEXPECT(has_arg(
        ranges::to<llvm::SmallVector<const char*>>(
            views::transform(for_link.arguments, [](const std::string& s) { return s.c_str(); })),
        "ONLY_LINK"));
    auto item_link = project.current_context_item(fid, for_link);
    ZASSERT(item_link);
    ZEXPECT(item_link->same_context(listed[0]));

    // Preamble PCH keys differ by input spelling directory even on identical text.
    SourceText source("#include \"macros.h\"\nint v = WHICH;\n");
    Imports imports;
    auto pch_link = project.preamble_pch(fid, source, std::nullopt, for_link, imports, "", false);
    auto pch_real = project.preamble_pch(fid, source, std::nullopt, for_real, imports, "", false);
    ZASSERT(pch_link.request);
    ZASSERT(pch_real.request);
    ZEXPECT(pch_link.request->pch_key != pch_real.request->pch_key);
}

ZEST_CASE(DeclaredPCHWriterKeepsOwnSpelling) {
    TempDir tmp;
    tmp.touch("real/pch.h", "int pch_decl;\n");
    tmp.touch("src/a.cc", "int a = pch_decl;\n");
    tmp.mkdir("link");
    ZASSERT(!fs::create_symlink(tmp.path("real/pch.h"), tmp.path("link/pch.h")));
    auto pch = tmp.path("pch.h.pch");

    FileTable files;
    Project project{files, CanonicalPath(Spelling::absolute(tmp.root))};
    skip_toolchain_query(project);
    auto writes = std::format("clang++ -Xclang -emit-pch -x c++-header -o {} {}",
                              pch,
                              tmp.path("link/pch.h"));
    project.cdb.add_command(tmp.root, tmp.path("link/pch.h"), llvm::StringRef(writes));
    auto reads =
        std::format("clang++ -Xclang -include-pch -Xclang {} {}", pch, tmp.path("src/a.cc"));
    project.cdb.add_command(tmp.root, tmp.path("src/a.cc"), llvm::StringRef(reads));

    auto consumer = files.intern(Spelling::absolute(tmp.path("src/a.cc")));
    auto selection = project.select_command(consumer);
    auto writer = project.pch_writer(consumer, selection);
    ZASSERT(writer);
    ZEXPECT(project.input_spelling(*writer) == Spelling::absolute(tmp.path("link/pch.h")));
    auto request = project.declared_pch_request(*writer);
    ZASSERT(request.writer);
    ZEXPECT(llvm::StringRef(request.params.arguments.back()) ==
            Spelling::absolute(tmp.path("link/pch.h")).str());
}

ZEST_CASE(EntrySpellingDrivesLanguage) {
    TempDir tmp;
    tmp.touch("real.cpp", "int x;\n");
    ZASSERT(!fs::create_symlink(tmp.path("real.cpp"), tmp.path("alias.c")));

    FileTable files;
    Project project{files, CanonicalPath(Spelling::absolute(tmp.root))};
    skip_toolchain_query(project);
    auto c_cmd = std::format("clang {}", tmp.path("alias.c"));
    auto cpp_cmd = std::format("clang {}", tmp.path("real.cpp"));
    ZASSERT(project.cdb.add_command(tmp.root, tmp.path("alias.c"), llvm::StringRef(c_cmd)));
    ZASSERT(project.cdb.add_command(tmp.root, tmp.path("real.cpp"), llvm::StringRef(cpp_cmd)));

    auto fid = files.intern(Spelling::absolute(tmp.path("real.cpp")));
    auto c_sel =
        project.select_command(fid,
                               {.preferred_spelling = Spelling::absolute(tmp.path("alias.c"))});
    auto cpp_sel =
        project.select_command(fid,
                               {.preferred_spelling = Spelling::absolute(tmp.path("real.cpp"))});
    ZEXPECT(llvm::StringRef(c_sel.ref.language.value) == "c");
    ZEXPECT(llvm::StringRef(cpp_sel.ref.language.value) == "c++");
}

};  // ZEST_SUITE(ResolveCommand)

}  // namespace
}  // namespace clice::testing
