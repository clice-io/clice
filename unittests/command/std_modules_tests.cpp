module clice;

import :command.table;
import :command.toolchain;
import :unittests.utils;
import :unittests.utils.toolchain_fixture;
import :vfs.file_system;
import :vfs.path;

namespace clice::testing {

namespace {

ZEST_SUITE(StdModulesTests, ToolchainFixture) {

ZEST_CASE(ParseP3286Manifest) {
    auto msvc_ref = [&](llvm::StringRef dir) {
        tmp.touch(std::format("{}/include/yvals_core.h", dir), "");
        tmp.touch(std::format("{}/include/yvals.h", dir), "");
        auto inc = tmp.path(std::format("{}/include", dir));
        return unqueried(
            add(std::format("{}.cpp", dir), {"clang++", "-std=c++23", "-I", inc.c_str()}));
    };

    // P3286 manifest with relative paths, local-arguments, and a non-std entry.
    tmp.touch("vc0/share/libc++/v1/std.cppm", "export module std;\n");
    tmp.touch("vc0/share/libc++/v1/std.compat.cppm", "export module std.compat;\n");
    tmp.touch("vc0/share/other.cppm", "export module other.lib;\n");
    tmp.touch("vc0/modules/modules.json", R"({
        "version": 1,
        "revision": 1,
        "modules": [
            {
                "logical-name": "std",
                "source-path": "../share/libc++/v1/std.cppm",
                "is-std-library": true,
                "local-arguments": {
                    "include-directories": ["../share/libc++/v1/inc"],
                    "system-include-directories": ["../share/libc++/v1"],
                    "definitions": [
                        { "name": "_LIBCPP_BUILDING_MODULE" },
                        { "name": "_LIBCPP_VERSION", "value": "230000" },
                        { "name": "_DEPRECATED_FLAG", "undef": true }
                    ]
                }
            },
            {
                "logical-name": "std.compat",
                "source-path": "../share/libc++/v1/std.compat.cppm",
                "is-std-library": true,
                "local-arguments": {
                    "system-include-directories": ["../share/libc++/v1"]
                }
            },
            {
                "logical-name": "other.lib",
                "source-path": "../share/other.cppm",
                "is-std-library": false
            }
        ]
    })");

    const auto& parsed = f.toolchain.std_modules(msvc_ref("vc0"));
    ZEXPECT(parsed.modules.size() == 2u);

    auto* std_mod = parsed.find("std");
    ZASSERT(std_mod != nullptr);
    ZEXPECT(std_mod->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc0/share/libc++/v1/std.cppm"))).str());
    ZASSERT(std_mod->include_dirs.size() == 1u);
    ZEXPECT(std_mod->include_dirs[0] ==
            CanonicalPath(Spelling::absolute(tmp.path("vc0/share/libc++/v1/inc"))).str());
    ZASSERT(std_mod->system_include_dirs.size() == 1u);
    ZEXPECT(std_mod->system_include_dirs[0] ==
            CanonicalPath(Spelling::absolute(tmp.path("vc0/share/libc++/v1"))).str());
    ZASSERT(std_mod->defines.size() == 2u);
    ZEXPECT(std_mod->defines[0] == "_LIBCPP_BUILDING_MODULE");
    ZEXPECT(std_mod->defines[1] == "_LIBCPP_VERSION=230000");
    ZASSERT(std_mod->undefines.size() == 1u);
    ZEXPECT(std_mod->undefines[0] == "_DEPRECATED_FLAG");

    auto* compat = parsed.find("std.compat");
    ZASSERT(compat != nullptr);
    ZEXPECT(
        compat->source_path ==
        CanonicalPath(Spelling::absolute(tmp.path("vc0/share/libc++/v1/std.compat.cppm"))).str());
    ZEXPECT(parsed.find("other.lib") == nullptr);

    // Mixed relative and absolute source-path entries, and missing source filtering.
    tmp.touch("vc1/modules/gcc/15/include/c++/bits/std.cc", "export module std;\n");
    tmp.touch("abs/std.compat.cc", "export module std.compat;\n");
    auto abs_source = CanonicalPath(Spelling::absolute(tmp.path("abs/std.compat.cc"))).str();
    std::string escaped_abs;
    for(char c: abs_source) {
        if(c == '\\') {
            escaped_abs += "\\\\";
        } else {
            escaped_abs.push_back(c);
        }
    }
    tmp.touch("vc1/modules/modules.json",
              std::format(R"({{
        "version": 1,
        "revision": 1,
        "modules": [
            {{
                "logical-name": "std",
                "source-path": "gcc/15/include/c++/bits/std.cc",
                "is-std-library": true
            }},
            {{
                "logical-name": "std.compat",
                "source-path": "{}",
                "is-std-library": true
            }}
        ]
    }})",
                          escaped_abs));

    const auto& mixed = f.toolchain.std_modules(msvc_ref("vc1"));
    ZEXPECT(mixed.modules.size() == 2u);
    ZEXPECT(
        mixed.find("std")->source_path ==
        CanonicalPath(Spelling::absolute(tmp.path("vc1/modules/gcc/15/include/c++/bits/std.cc")))
            .str());
    ZEXPECT(mixed.find("std.compat")->source_path == abs_source);
}

ZEST_CASE(SkipsNonStdAndRejectsInvalidManifest) {
    auto load_json = [&](llvm::StringRef dir, llvm::StringRef json) -> const StdModuleManifest& {
        tmp.touch(std::format("{}/include/yvals_core.h", dir), "");
        tmp.touch(std::format("{}/include/yvals.h", dir), "");
        tmp.touch(std::format("{}/modules/modules.json", dir), json);
        auto inc = tmp.path(std::format("{}/include", dir));
        return f.toolchain.std_modules(unqueried(
            add(std::format("{}.cpp", dir), {"clang++", "-std=c++23", "-I", inc.c_str()})));
    };

    tmp.touch("non_std/modules/std.cppm", "export module std;\n");
    ZEXPECT(load_json("non_std", R"({
        "version": 1,
        "modules": [
            { "logical-name": "std", "source-path": "std.cppm", "is-std-library": false }
        ]
    })")
                .empty());

    ZEXPECT(load_json("bad0", "not json").empty());
    ZEXPECT(load_json("bad1", "[]").empty());
    ZEXPECT(load_json("bad2", R"({"version": 2, "modules": []})").empty());
    ZEXPECT(load_json("bad3", R"({"version": 1})").empty());
    ZEXPECT(load_json("bad4",
                      R"({"version": 1, "modules": [{"logical-name": "std", "source-path": ""}]})")
                .empty());
}

ZEST_CASE(FindMsvcModules) {
    auto probe = [&](llvm::StringRef dir) -> const StdModuleManifest& {
        tmp.touch(std::format("{}/include/yvals_core.h", dir), "");
        tmp.touch(std::format("{}/include/yvals.h", dir), "");
        auto inc = tmp.path(std::format("{}/include", dir));
        return f.toolchain.std_modules(unqueried(
            add(std::format("{}.cpp", dir), {"clang++", "-std=c++23", "-I", inc.c_str()})));
    };

    // Shipped Microsoft STL schema (`module-sources` array).
    tmp.touch("vc0/modules/std.ixx", "export module std;\n");
    tmp.touch("vc0/modules/std.compat.ixx", "export module std.compat;\n");
    tmp.touch("vc0/modules/modules.json", R"({
        "version": 1,
        "revision": 0,
        "library": "microsoft/STL",
        "module-sources": [
            "std.ixx",
            "std.compat.ixx"
        ]
    })");

    const auto& from_shipped = probe("vc0");
    ZASSERT(from_shipped.find("std") != nullptr);
    ZASSERT(from_shipped.find("std.compat") != nullptr);
    ZEXPECT(from_shipped.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc0/modules/std.ixx"))).str());
    ZEXPECT(from_shipped.find("std.compat")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc0/modules/std.compat.ixx"))).str());

    // P3286 `modules` schema.
    tmp.touch("vc1/modules/std.ixx", "export module std;\n");
    tmp.touch("vc1/modules/std.compat.ixx", "export module std.compat;\n");
    tmp.touch("vc1/modules/modules.json", R"({
        "version": 1,
        "revision": 0,
        "modules": [
            { "logical-name": "std", "source-path": "std.ixx", "is-std-library": true },
            { "logical-name": "std.compat", "source-path": "std.compat.ixx", "is-std-library": true }
        ]
    })");

    const auto& from_json = probe("vc1");
    ZASSERT(from_json.find("std") != nullptr);
    ZASSERT(from_json.find("std.compat") != nullptr);
    ZEXPECT(from_json.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc1/modules/std.ixx"))).str());

    // Fallback when modules.json is absent or produces no entries.
    tmp.touch("vc2/modules/std.ixx", "export module std;\n");
    const auto& fallback = probe("vc2");
    ZASSERT(fallback.find("std") != nullptr);
    ZEXPECT(fallback.find("std.compat") == nullptr);
    ZEXPECT(fallback.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc2/modules/std.ixx"))).str());

    tmp.touch("vc3/modules/std.ixx", "export module std;\n");
    tmp.touch("vc3/modules/modules.json", "{ invalid json");
    const auto& broken_fallback = probe("vc3");
    ZASSERT(broken_fallback.find("std") != nullptr);
    ZEXPECT(broken_fallback.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc3/modules/std.ixx"))).str());
}

ZEST_CASE(ProbesAndCachesClang) {
    tmp.touch("sys/c++/v1/__config", "");
    tmp.touch("sys/share/libc++/v1/std.cppm", "export module std;\n");
    tmp.touch("sys/share/libc++/v1/std.compat.cppm", "export module std.compat;\n");
    auto manifest_path = tmp.path("sys/lib/libc++.modules.json");
    tmp.touch("sys/lib/libc++.modules.json", R"({
        "version": 1,
        "revision": 1,
        "modules": [
            {
                "logical-name": "std",
                "source-path": "../share/libc++/v1/std.cppm",
                "is-std-library": true,
                "local-arguments": {
                    "system-include-directories": ["../share/libc++/v1"],
                    "definitions": [{ "name": "STD_MOD_DEF", "value": "1" }]
                }
            },
            {
                "logical-name": "std.compat",
                "source-path": "../share/libc++/v1/std.compat.cppm",
                "is-std-library": true
            }
        ]
    })");
    auto count_file = tmp.path("probe-count");
    auto job = clang_job_of(std::format(
        R"("-cc1" "-triple" "x86_64-unknown-linux-gnu" "-std=c++23" "-x" "c++" "-internal-isystem" "{}")",
        tmp.path("sys/c++/v1")));
    auto driver = fake_driver("clang++",
                              std::format(R"(for arg in "$@"; do
  case "$arg" in
    -print-library-module-manifest-path)
      echo x >> '{}'
      echo '<NOT PRESENT>'
      exit 0
      ;;
    -print-file-name=libc++.modules.json)
      echo x >> '{}'
      echo '{}'
      exit 0
      ;;
  esac
done
echo '{}' >&2
echo '#define __cplusplus 202302L'
)",
                                          count_file,
                                          count_file,
                                          manifest_path,
                                          job));

    auto ref_a =
        add("a.cpp", {driver.c_str(), "-std=c++23", "-fmodules-driver", "-Werror", "-DFOO=1"});
    auto ref_b = add("b.cpp", {driver.c_str(), "-std=c++23", "-Wall", "-DBAR=2", "-I/some/dir"});

    const auto& first = f.toolchain.std_modules(ref_a);
    ZASSERT(first.find("std") != nullptr);
    ZASSERT(first.find("std.compat") != nullptr);

    // Second file differs only in user content and diagnostics: cache hit,
    // no extra driver invocations.
    const auto& second = f.toolchain.std_modules(ref_b);
    ZEXPECT(&first == &second);

    auto log = vfs::read_text(count_file);
    ZASSERT(log);
    ZEXPECT(ranges::count(*log, 'x') == 2);

    // Synthesized CommandID carries manifest local-arguments, strips -Werror
    // and user -D/-I, and renders through the ordinary Toolchain::render path.
    auto* entry = first.find("std");
    auto cmd_id = f.toolchain.std_module_command(ref_a, *entry);
    auto std_fid = f.file_table.intern(Spelling::absolute(entry->source_path));
    CommandRef std_ref{std_fid,
                       cmd_id,
                       f.commands.input_kind(cmd_id, entry->source_path),
                       CommandSource::Default};
    auto rendered = f.toolchain.render(std_ref, entry->source_path);
    ZEXPECT(contains(rendered.argv, "-Wno-reserved-module-identifier"));
    ZEXPECT(adjacent(rendered.argv, "-D", "STD_MOD_DEF=1"));
    ZEXPECT(adjacent(rendered.argv,
                     "-isystem",
                     CanonicalPath(Spelling::absolute(tmp.path("sys/share/libc++/v1"))).str()));
    ZEXPECT(!contains(rendered.argv, "-Werror"));
    ZEXPECT(!contains(rendered.argv, "FOO=1"));

    // Turning query_toolchain off must never spawn the driver.
    const auto& off = f.toolchain.std_modules(unqueried(ref_a));
    ZEXPECT(off.empty());
}

ZEST_CASE(ProbesGccManifest) {
    tmp.touch("gcc/include/c++/bits/c++config.h", "");
    tmp.touch("gcc/include/c++/bits/std.cc", "export module std;\n");
    auto manifest_path = tmp.path("gcc/lib/libstdc++.modules.json");
    tmp.touch("gcc/lib/libstdc++.modules.json", R"({
        "version": 1,
        "revision": 1,
        "modules": [
            {
                "logical-name": "std",
                "source-path": "../include/c++/bits/std.cc",
                "is-std-library": true
            }
        ]
    })");
    auto job = clang_job_of(std::format(
        R"("-cc1" "-triple" "x86_64-unknown-linux-gnu" "-std=c++23" "-x" "c++" "-internal-isystem" "{}")",
        tmp.path("gcc/include/c++")));
    auto driver = fake_driver("g++",
                              std::format(R"(for arg in "$@"; do
  if [ "$arg" = "-print-file-name=libstdc++.modules.json" ]; then
    echo '{}'
    exit 0
  fi
done
echo '{}' >&2
echo '#define __cplusplus 202302L'
)",
                                          manifest_path,
                                          job));

    auto ref = add("main.cpp", {driver.c_str(), "-std=c++23"});
    const auto& manifest = f.toolchain.std_modules(ref);
    ZASSERT(manifest.find("std") != nullptr);
    ZEXPECT(manifest.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("gcc/include/c++/bits/std.cc"))).str());
}

ZEST_CASE(RetriesTransientFailure) {
    tmp.touch("sys/c++/v1/__config", "");
    tmp.touch("sys/share/libc++/v1/std.cppm", "export module std;\n");
    auto manifest_path = tmp.path("sys/lib/libc++.modules.json");
    tmp.touch("sys/lib/libc++.modules.json", R"({
        "version": 1,
        "revision": 1,
        "modules": [
            {
                "logical-name": "std",
                "source-path": "../share/libc++/v1/std.cppm",
                "is-std-library": true
            }
        ]
    })");
    auto fail_gate = tmp.path("fail-manifest");
    tmp.touch("fail-manifest", "1");
    auto job = clang_job_of(std::format(
        R"("-cc1" "-triple" "x86_64-unknown-linux-gnu" "-std=c++23" "-x" "c++" "-internal-isystem" "{}")",
        tmp.path("sys/c++/v1")));
    auto driver = fake_driver("clang++",
                              std::format(R"(for arg in "$@"; do
  case "$arg" in
    -print-library-module-manifest-path)
      echo '<NOT PRESENT>'
      exit 0
      ;;
    -print-file-name=libc++.modules.json)
      if [ -f '{}' ]; then
        echo 'transient driver failure' >&2
        exit 1
      fi
      echo '{}'
      exit 0
      ;;
  esac
done
echo '{}' >&2
echo '#define __cplusplus 202302L'
)",
                                          fail_gate,
                                          manifest_path,
                                          job));

    auto ref = add("main.cpp", {driver.c_str(), "-std=c++23"});
    ZEXPECT(f.toolchain.std_modules(ref).empty());

    fs::remove(fail_gate);
    // Cooldown still active: negative cache blocks immediate retry.
    ZEXPECT(f.toolchain.std_modules(ref).empty());

    // Once cooldown elapses, the failed probe retries and caches success.
    f.toolchain.set_failed_retry(chrono::seconds(0));
    const auto& recovered = f.toolchain.std_modules(ref);
    ZASSERT(recovered.find("std") != nullptr);
    ZEXPECT(&f.toolchain.std_modules(ref) == &recovered);
}

ZEST_CASE(SkipsResourceDirWrapper) {
    // Clang's resource dir ships a yvals_core.h wrapper ahead of MSVC STL's
    // include directory; detection must skip it and find the real STL directory.
    tmp.touch("res/include/yvals_core.h", "// clang wrapper\n");
    tmp.touch("vc/include/yvals_core.h", "");
    tmp.touch("vc/include/yvals.h", "");
    tmp.touch("vc/modules/std.ixx", "export module std;\n");
    tmp.touch("vc/modules/modules.json", R"({
        "version": 1,
        "revision": 0,
        "library": "microsoft/STL",
        "module-sources": ["std.ixx"]
    })");

    auto job = clang_job_of(std::format(
        R"("-cc1" "-triple" "x86_64-pc-windows-msvc" "-std=c++23" "-x" "c++" "-internal-isystem" "{}" "-internal-isystem" "{}")",
        tmp.path("res/include"),
        tmp.path("vc/include")));
    auto driver =
        fake_driver("clang++",
                    std::format("echo '{}' >&2\necho '#define __cplusplus 202302L'\n", job));
    auto ref = add("main.cpp", {driver.c_str(), "-std=c++23"});
    const auto& manifest = f.toolchain.std_modules(ref);
    ZASSERT(manifest.find("std") != nullptr);
    ZEXPECT(manifest.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc/modules/std.ixx"))).str());
}

ZEST_CASE(PreservesXclangSemantic) {
    tmp.touch("sys/share/libc++/v1/std.cppm", "export module std;\n");
    StdModuleEntry entry{
        .logical_name = "std",
        .source_path =
            CanonicalPath(Spelling::absolute(tmp.path("sys/share/libc++/v1/std.cppm"))).str(),
    };
    auto ref = add("main.cpp",
                   {"clang++",
                    "-std=c++23",
                    "-Xclang",
                    "-fno-rtti",
                    "-Xclang",
                    "-include",
                    "-Xclang",
                    "pch.h",
                    "-Xclang",
                    "-Werror"});
    auto cmd_id = f.toolchain.std_module_command(ref, entry);
    auto std_fid = f.file_table.intern(Spelling::absolute(entry.source_path));
    CommandRef std_ref{std_fid,
                       cmd_id,
                       f.commands.input_kind(cmd_id, entry.source_path),
                       CommandSource::Default};
    auto argv = f.toolchain.render_for_clang(std_ref, entry.source_path);
    ZEXPECT(adjacent(argv, "-Xclang", "-fno-rtti"));
    ZEXPECT(!contains(argv, "-include"));
    ZEXPECT(!contains(argv, "pch.h"));
    ZEXPECT(!contains(argv, "-Werror"));
}

ZEST_CASE(ResolvesRelativeManifest) {
    tmp.touch("gcc/include/c++/bits/c++config.h", "");
    tmp.touch("gcc/include/c++/bits/std.cc", "export module std;\n");
    tmp.touch("gcc/lib/libstdc++.modules.json", R"({
        "version": 1,
        "revision": 1,
        "modules": [
            {
                "logical-name": "std",
                "source-path": "../include/c++/bits/std.cc",
                "is-std-library": true
            }
        ]
    })");
    auto job = clang_job_of(std::format(
        R"("-cc1" "-triple" "x86_64-unknown-linux-gnu" "-std=c++23" "-x" "c++" "-internal-isystem" "{}")",
        tmp.path("gcc/include/c++")));
    fake_driver("g++",
                std::format(R"(for arg in "$@"; do
  if [ "$arg" = "-print-file-name=libstdc++.modules.json" ]; then
    echo 'gcc/lib/libstdc++.modules.json'
    exit 0
  fi
done
echo '{}' >&2
echo '#define __cplusplus 202302L'
)",
                            job));

    auto ref = add("main.cpp", {"./g++", "-std=c++23"});
    const auto& manifest = f.toolchain.std_modules(ref);
    ZASSERT(manifest.find("std") != nullptr);
    ZEXPECT(manifest.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("gcc/include/c++/bits/std.cc"))).str());
}

ZEST_CASE(SeparatesMsvcIncludeDirs) {
    for(llvm::StringRef vc: {"vc1", "vc2"}) {
        tmp.touch(std::format("{}/include/yvals_core.h", vc), "");
        tmp.touch(std::format("{}/include/yvals.h", vc), "");
        tmp.touch(std::format("{}/modules/std.ixx", vc), "export module std;\n");
        tmp.touch(std::format("{}/modules/modules.json", vc), R"({
            "version": 1,
            "revision": 0,
            "library": "microsoft/STL",
            "module-sources": ["std.ixx"]
        })");
    }
    auto job = clang_job_of(R"("-cc1" "-triple" "x86_64-pc-windows-msvc" "-std=c++23" "-x" "c++")");
    auto driver =
        fake_driver("clang++",
                    std::format("echo '{}' >&2\necho '#define __cplusplus 202302L'\n", job));
    auto vc1_inc = tmp.path("vc1/include");
    auto vc2_inc = tmp.path("vc2/include");
    auto proj_inc = tmp.path("proj/include");
    auto ref_a =
        add("a.cpp", {driver.c_str(), "-std=c++23", "-I", proj_inc.c_str(), "-I", vc1_inc.c_str()});
    auto ref_b = add("b.cpp", {driver.c_str(), "-std=c++23", "-I", vc2_inc.c_str()});

    const auto& first = f.toolchain.std_modules(ref_a);
    const auto& second = f.toolchain.std_modules(ref_b);
    ZASSERT(first.find("std") != nullptr);
    ZASSERT(second.find("std") != nullptr);
    ZEXPECT(first.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc1/modules/std.ixx"))).str());
    ZEXPECT(second.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc2/modules/std.ixx"))).str());

    // Synthesized command retains the stdlib-selecting -I while still dropping
    // unrelated project -I directories.
    auto* entry_a = first.find("std");
    auto cmd_a = f.toolchain.std_module_command(ref_a, *entry_a);
    auto std_fid = f.file_table.intern(Spelling::absolute(entry_a->source_path));
    CommandRef std_ref{std_fid,
                       cmd_a,
                       f.commands.input_kind(cmd_a, entry_a->source_path),
                       CommandSource::Default};
    auto argv_a = f.toolchain.render_for_clang(std_ref, entry_a->source_path);
    ZEXPECT(adjacent(argv_a, "-I", Spelling::absolute(vc1_inc).str()));
    ZEXPECT(!contains(argv_a, Spelling::absolute(proj_inc).str()));

    // Filesystem-only MSVC discovery still succeeds when the compiler driver
    // fails its frontend query.
    auto broken = fake_driver("clang-broken", "exit 1\n");
    auto ref_broken = add("c.cpp", {broken.c_str(), "-std=c++23", "-I", vc1_inc.c_str()});
    const auto& from_broken = f.toolchain.std_modules(ref_broken);
    ZASSERT(from_broken.find("std") != nullptr);
    ZEXPECT(from_broken.find("std")->source_path ==
            CanonicalPath(Spelling::absolute(tmp.path("vc1/modules/std.ixx"))).str());
}

};  // ZEST_SUITE(StdModulesTests)

}  // namespace

}  // namespace clice::testing
