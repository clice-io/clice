module clice;

import :command.table;
import :command.toolchains.cl;
import :unittests.utils;
import :unittests.utils.platform;
import :unittests.utils.toolchain_fixture;
import :vfs.file_system;
import :vfs.path;

namespace clice::testing {

namespace {

using namespace std::literals;

ZEST_SUITE(CLTests, ToolchainFixture) {

ZEST_CASE(CLOutput) {
    auto output = parse_cl_output(
        "msvc_lang 202400L\r\nmsc_full_ver 194435207\r\nm_ix86 600\r\nm_x64 _M_X64\r\n");
    ZEXPECT(output.standard == "c++26");
    ZEXPECT(output.version == "19.44.35207");
    ZEXPECT(output.target == "i686-pc-windows-msvc");
    ZEXPECT(parse_cl_output("msvc_lang 202700L").standard == "c++2d");

    /// A C input has no `_MSVC_LANG`: the name stays as written.
    auto c = parse_cl_output("msvc_lang _MSVC_LANG\nmsc_full_ver 192930133\n");
    ZEXPECT(c.standard.empty());
    ZEXPECT(c.version == "19.29.30133");
    ZEXPECT(c.target.empty());

    ZEXPECT(parse_cl_output("m_x64 100\nm_amd64 100\n").target == "x86_64-pc-windows-msvc");
    ZEXPECT(parse_cl_output("m_amd64 100\n").target == "x86_64-pc-windows-msvc");
    ZEXPECT(parse_cl_output("m_arm64 1\n").target == "aarch64-pc-windows-msvc");
    ZEXPECT(parse_cl_output("m_arm 7\n").target == "thumbv7a-pc-windows-msvc");
    /// ARM64EC defines _M_X64 and _M_AMD64 too, regardless of order.
    ZEXPECT(parse_cl_output("m_x64 100\nm_amd64 1\nm_arm64ec 1\n").target ==
            "arm64ec-pc-windows-msvc");
    ZEXPECT(parse_cl_output("m_arm64ec 1\nm_x64 100\n").target == "arm64ec-pc-windows-msvc");
}

/// A cl answering the macro query as cl 19.44 does, and rejecting a flag
/// spelled for clang's cl mode as cl does (`/WX` renders as -Werror: D8021).
std::string fake_cl(llvm::StringRef name = "cl") {
    return fake_driver(name, R"(case " $* " in *" -W"*|*" /clang:"*)
  echo "cl : Command line error D8021 : invalid numeric argument '/Werror'"
  exit 2 ;;
esac
case " $* " in
*" /std:c++17 "*) echo 'msvc_lang 201703L' ;;
*) echo 'msvc_lang 202400L' ;;
esac
echo 'msc_full_ver 194435207'
)");
}

/// The standard the cc1 command compiles in: its last -std.
llvm::StringRef last_standard(llvm::ArrayRef<const char*> argv) {
    for(llvm::StringRef arg: views::reverse(argv)) {
        if(arg.starts_with("-std=")) {
            return arg;
        }
    }
    return {};
}

ZEST_CASE(CLStandardAndVersion) {
    // `/std:c++latest` means the compiler's newest standard, not the linked
    // clang's: C++26 to cl 19.44, whose version the job takes too. cl hears
    // the standard alone: the command's other flags are spelled for clang.
    auto cl = fake_cl();
    auto argv = f.resolve(add("a.cpp", {cl.c_str(), "/std:c++latest", "/WX-", "/Wall"}));
    ZEXPECT(last_standard(argv) == "-std=c++26");
    ZEXPECT(contains(argv, "-fms-compatibility-version=19.44.35207"));
}

ZEST_CASE(CLKeepsClangSpellings) {
    // A standard and a version set in clang's spelling stay clang's reading.
    auto cl = fake_cl();
    auto argv = f.resolve(add("a.cpp",
                              {cl.c_str(),
                               "/std:c++17",
                               "/clang:-std=c++23",
                               "/clang:-fms-compatibility-version=19.29"}));
    ZEXPECT(last_standard(argv) == "-std=c++23");
    ZEXPECT(!contains(argv, "-fms-compatibility-version=19.44.35207"));
}

ZEST_CASE(CLWarningsStayWarnings) {
    // clang warns of what cl does not: cl's /WX makes no errors of those.
    // clang-cl's stays.
    auto cl = fake_cl();
    ZEXPECT(!contains(f.resolve(add("a.cpp", {cl.c_str(), "/WX"})), "-Werror"));
    auto clang_cl = fake_cl("clang-cl");
    ZEXPECT(contains(f.resolve(add("b.cpp", {clang_cl.c_str(), "/WX"})), "-Werror"));
}

ZEST_CASE(CLRuntimeChecks) {
    // cl defines __MSVC_RUNTIME_CHECKS for its runtime checks; clang-cl
    // ignores /RTC and defines nothing.
    auto cl = fake_cl();
    auto argv = f.resolve(add("a.cpp", {cl.c_str(), "/RTC1"}));
    ZEXPECT(adjacent(argv, "-D", "__MSVC_RUNTIME_CHECKS"));
    auto clang_cl = fake_cl("clang-cl");
    argv = f.resolve(add("b.cpp", {clang_cl.c_str(), "/RTC1"}));
    ZEXPECT(!adjacent(argv, "-D", "__MSVC_RUNTIME_CHECKS"));
}

ZEST_CASE(CLSwitchMacros) {
    // cl defines macros for switches clang-cl ignores, the last of a switch
    // and its negation deciding; clang-cl defines none of them.
    auto cl = fake_cl();
    auto argv = f.resolve(add("a.cpp", {cl.c_str(), "/GZ", "/sdl", "/guard:cf", "/utf-8"}));
    ZEXPECT(adjacent(argv, "-D", "__MSVC_RUNTIME_CHECKS"));
    ZEXPECT(adjacent(argv, "-D", "_GUARDOVERFLOW_CRT_ALLOCATORS=1"));
    ZEXPECT(adjacent(argv, "-D", "_CONTROL_FLOW_GUARD=1"));
    ZEXPECT(adjacent(argv, "-D", "_UTF8=1"));
    argv = f.resolve(add("b.cpp", {cl.c_str(), "/sdl", "/sdl-", "/guard:cf", "/guard:cf-"}));
    ZEXPECT(!adjacent(argv, "-D", "_GUARDOVERFLOW_CRT_ALLOCATORS=1"));
    ZEXPECT(!adjacent(argv, "-D", "_CONTROL_FLOW_GUARD=1"));
    auto clang_cl = fake_cl("clang-cl");
    argv = f.resolve(add("c.cpp", {clang_cl.c_str(), "/sdl", "/guard:cf", "/utf-8"}));
    ZEXPECT(!adjacent(argv, "-D", "_GUARDOVERFLOW_CRT_ALLOCATORS=1"));
    ZEXPECT(!adjacent(argv, "-D", "_CONTROL_FLOW_GUARD=1"));
    ZEXPECT(!adjacent(argv, "-D", "_UTF8=1"));
}

ZEST_CASE(CLToolsetHeaders) {
    // A cl.exe compiles with the headers of its own toolset, not the
    // newest one installed, outside a developer prompt.
    ScopedEnv outside_prompt("INCLUDE", std::nullopt);
    auto toolset = tmp.path("MSVC/14.29.30133");
    auto cl = path::join(toolset, "bin", "Hostx64", "x64", "cl.exe");
    auto argv = f.resolve(unqueried(add("a.cpp", {cl.c_str(), "/c"})));
    ZEXPECT(adjacent(argv, "-internal-isystem", path::join(toolset, "include")));
}

ZEST_CASE(CLPromptHeaders) {
    // Inside a developer prompt, the INCLUDE it sets lists the build's
    // headers.
    auto headers = tmp.path("prompt/include");
    ScopedEnv inside_prompt("INCLUDE", headers);
    auto toolset = tmp.path("MSVC/14.29.30133");
    auto cl = path::join(toolset, "bin", "Hostx64", "x64", "cl.exe");
    auto argv = f.resolve(unqueried(add("a.cpp", {cl.c_str(), "/c"})));
    ZEXPECT(adjacent(argv, "-internal-isystem", headers));
    ZEXPECT(!adjacent(argv, "-internal-isystem", path::join(toolset, "include")));
}

ZEST_CASE(CLSkipsClangConfig) {
    // The configuration file of a clang-cl installed beside a cl configures
    // that clang-cl alone: clang's driver reading cl's command takes none
    // of it.
    tmp.touch("clang-cl.cfg", "-DFROM_CLANG_CFG\n");
    auto configured = [](llvm::ArrayRef<const char*> argv) {
        return ranges::any_of(argv,
                              [](llvm::StringRef arg) { return arg.contains("FROM_CLANG_CFG"); });
    };
    auto cl = fake_cl();
    ZEXPECT(!configured(f.resolve(add("a.cpp", {cl.c_str(), "/c"}))));
    auto clang_cl = fake_cl("clang-cl");
    ZEXPECT(configured(f.resolve(add("b.cpp", {clang_cl.c_str(), "/c"}))));
}

ZEST_CASE(ClangCLOwnVersion) {
    // clang-cl's version is the toolset its flags select, which the job
    // finds as clang-cl does; its standard is still its own to tell.
    auto clang_cl = fake_cl("clang-cl");
    auto argv = f.resolve(add("a.cpp", {clang_cl.c_str(), "/std:c++latest"}));
    ZEXPECT(last_standard(argv) == "-std=c++26");
    ZEXPECT(!contains(argv, "-fms-compatibility-version=19.44.35207"));
}

ZEST_CASE(ClangCLBuiltinHeaders) {
    // clang-cl's own builtin headers, in the resource directory its job
    // names, stay right after clice's.
    tmp.touch("llvm/lib/clang/20/include/xray/xray_interface.h");
    auto job =
        clang_job_of(std::format(R"("-cc1" "-resource-dir" "{}")", tmp.path("llvm/lib/clang/20")),
                     tmp.path("llvm/bin/clang-cl"));
    auto clang_cl = fake_driver("clang-cl",
                                std::format(R"(case " $* " in *" -v "*)
  echo '{}' >&2 ;;
esac
echo 'msvc_lang 202002L'
echo 'msc_full_ver 194435207'
)",
                                            job));
    auto argv = f.resolve(add("a.cpp", {clang_cl.c_str()}));
    auto builtin_headers = path::join(resource_dir(), "include");
    auto ours = ranges::find_if(argv, [&](llvm::StringRef arg) { return arg == builtin_headers; });
    ZASSERT(argv.end() - ours > 2);
    ZEXPECT(ours[1] == "-internal-isystem"sv);
    ZEXPECT(ours[2] == tmp.path("llvm/lib/clang/20/include"));
}

ZEST_CASE(IntelCLHostJob) {
    // icx-cl takes cl's options, and its SYCL compilation reads as the
    // host job, built after the device's.
    auto icx = fake_cl("icx-cl");
    auto argv = f.resolve(add("a.cpp", {icx.c_str(), "/DWIN32", "/EHsc", "-fsycl", "/c"}));
    ZEXPECT(contains(argv, "-fsycl-is-host"));
    ZEXPECT(!contains(argv, "-fsycl-is-device"));
    ZEXPECT(adjacent(argv, "-D", "WIN32"));
    ZEXPECT(contains(argv, "-fcxx-exceptions"));
}

ZEST_CASE(UnqueriedCLRunsNothing) {
    // Nor is cl asked its standard: clang's own cl mode reads the command.
    auto ran = tmp.path("ran");
    auto cl = fake_driver("cl", std::format("touch '{}'\n", ran));
    auto argv = f.resolve(unqueried(add("a.cpp", {cl.c_str(), "/std:c++17"})));
    ZEXPECT(contains(argv, "-std=c++17"));
    ZEXPECT(!fs::exists(ran));
}

ZEST_CASE(UnqueriedTargetFromName) {
    // A clang-cl that is not here reads for the target its name sets, as
    // any other unqueried driver does.
    auto cl = tmp.path("aarch64-pc-windows-msvc-clang-cl");
    auto argv = f.resolve(unqueried(add("a.cpp", {cl.c_str(), "/c"})));
    auto triple = ranges::find_if(argv, [](llvm::StringRef arg) { return arg == "-triple"; });
    ZASSERT(triple != argv.end());
    ZASSERT(triple + 1 != argv.end());
    ZEXPECT(llvm::StringRef(*(triple + 1)).starts_with("aarch64-pc-windows-msvc"));
}

/// The triple the cc1 command compiles for.
llvm::StringRef resolved_triple(llvm::ArrayRef<const char*> argv) {
    auto it = ranges::find_if(argv, [](llvm::StringRef arg) { return arg == "-triple"; });
    if(it == argv.end() || it + 1 == argv.end()) {
        return {};
    }
    return *(it + 1);
}

ZEST_CASE(CLTargetArchitecture) {
    // cl's architecture macros select the matching Windows target triple,
    // including x86 (where __stdcall is distinct from __cdecl), arm64,
    // arm64EC (forwarded to cl), and arm32.
    auto fake_arch_cl = [&](llvm::StringRef name, llvm::StringRef body) {
        return fake_driver(name,
                           std::format("echo 'msvc_lang 202002L'\n"
                                       "echo 'msc_full_ver 194435207'\n{}",
                                       body));
    };
    auto make_cl_in = [&](llvm::StringRef dir, llvm::StringRef body) {
        tmp.mkdir(dir);
        return fake_arch_cl(std::format("{}/cl", dir), body);
    };

    auto cl_x86 = make_cl_in("x86", "echo 'm_ix86 600'\n");
    auto argv = f.resolve(add("x86.cpp", {cl_x86.c_str(), "/c"}));
    ZEXPECT(resolved_triple(argv).starts_with("i686-pc-windows-msvc"));
    ZEXPECT(adjacent(argv, "-target-cpu", "pentium4"));

    // Calling convention switches apply under the x86 target.
    argv = f.resolve(add("x86_gz.cpp", {cl_x86.c_str(), "/Gz", "/c"}));
    ZEXPECT(resolved_triple(argv).starts_with("i686-pc-windows-msvc"));
    ZEXPECT(contains(argv, "-fdefault-calling-conv=stdcall"));

    // An explicit --target (e.g. from clice.toml append) overrides cl's target.
    argv = f.resolve(
        add("x86_override.cpp", {cl_x86.c_str(), "--target=x86_64-pc-windows-msvc", "/c"}));
    ZEXPECT(resolved_triple(argv).starts_with("x86_64-pc-windows-msvc"));
    argv = f.resolve(
        add("x86_clang_override.cpp", {cl_x86.c_str(), "/clang:--target=x86_64-pc-windows-msvc"}));
    ZEXPECT(resolved_triple(argv).starts_with("x86_64-pc-windows-msvc"));

    auto cl_x64 = make_cl_in("x64", "echo 'm_x64 100'\necho 'm_amd64 100'\n");
    ZEXPECT(resolved_triple(f.resolve(add("x64.cpp", {cl_x64.c_str(), "/c"})))
                .starts_with("x86_64-pc-windows-msvc"));

    auto cl_arm64 = make_cl_in("arm64", R"(case " $* " in
*" /arm64EC "*) echo 'm_x64 100'; echo 'm_amd64 1'; echo 'm_arm64ec 1' ;;
*) echo 'm_arm64 1' ;;
esac
)");
    ZEXPECT(resolved_triple(f.resolve(add("arm64.cpp", {cl_arm64.c_str(), "/c"})))
                .starts_with("aarch64-pc-windows-msvc"));
    ZEXPECT(resolved_triple(f.resolve(add("arm64ec.cpp", {cl_arm64.c_str(), "/arm64EC", "/c"})))
                .starts_with("arm64ec-pc-windows-msvc"));

    auto cl_arm = make_cl_in("arm", "echo 'm_arm 7'\n");
    ZEXPECT(resolved_triple(f.resolve(add("arm.cpp", {cl_arm.c_str(), "/c"})))
                .starts_with("thumbv7-pc-windows-msvc"));

    // clang-cl's -m32 and --config target override its default x64 target,
    // and default clang-cl.cfg retains its pinned triple version.
    auto clang_cl = fake_arch_cl("clang-cl", "echo 'm_x64 100'\n");
    ZEXPECT(resolved_triple(f.resolve(add("clang_cl_m32.cpp", {clang_cl.c_str(), "-m32", "/c"})))
                .starts_with("i386-pc-windows-msvc"));

    tmp.touch("x86.cfg", "--target=i686-pc-windows-msvc19.29.0\n");
    auto cfg = "--config=" + tmp.path("x86.cfg");
    auto cfg_argv = f.resolve(add("clang_cl_cfg.cpp", {clang_cl.c_str(), cfg.c_str(), "/c"}));
    ZEXPECT(resolved_triple(cfg_argv) == "i686-pc-windows-msvc19.29.0");
    ZEXPECT(contains(cfg_argv, "-fms-compatibility-version=19.29.0"));

    tmp.mkdir("default_cfg");
    tmp.touch("default_cfg/clang-cl.cfg", "--target=x86_64-pc-windows-msvc19.29.30133\n");
    auto default_cfg_cl = fake_arch_cl("default_cfg/clang-cl", "echo 'm_x64 100'\n");
    auto default_cfg_argv = f.resolve(add("clang_cl_default_cfg.cpp", {default_cfg_cl.c_str()}));
    ZEXPECT(resolved_triple(default_cfg_argv) == "x86_64-pc-windows-msvc19.29.30133");
}

ZEST_CASE(UnqueriedCLPathTarget) {
    // An unqueried cl.exe in a Visual Studio toolset layout reads for its
    // path's target architecture, even inside a developer prompt (INCLUDE set),
    // unless overridden by --target or /arm64EC.
    ScopedEnv inside_prompt("INCLUDE", tmp.path("prompt/include"));
    auto toolset = tmp.path("MSVC/14.44.35207");
    auto x86 = path::join(toolset, "bin", "Hostx64", "x86", "cl.exe");
    auto arm64 = path::join(toolset, "bin", "Hostx64", "arm64", "cl.exe");
    auto arm = path::join(toolset, "bin", "Hostx64", "arm", "cl.exe");
    auto prefixed_clang_cl = tmp.path("aarch64-pc-windows-msvc-clang-cl");

    ZEXPECT(resolved_triple(f.resolve(unqueried(add("a.cpp", {x86.c_str(), "/c"}))))
                .starts_with("i686-pc-windows-msvc"));
    ZEXPECT(resolved_triple(f.resolve(unqueried(add("b.cpp", {arm64.c_str(), "/c"}))))
                .starts_with("aarch64-pc-windows-msvc"));
    ZEXPECT(resolved_triple(f.resolve(unqueried(add("c.cpp", {arm64.c_str(), "/arm64EC", "/c"}))))
                .starts_with("arm64ec-pc-windows-msvc"));
    ZEXPECT(resolved_triple(f.resolve(unqueried(add("d.cpp", {arm.c_str(), "/c"}))))
                .starts_with("thumbv7-pc-windows-msvc"));
    ZEXPECT(resolved_triple(f.resolve(unqueried(
                                add("e.cpp", {x86.c_str(), "--target=x86_64-pc-windows-msvc"}))))
                .starts_with("x86_64-pc-windows-msvc"));
    ZEXPECT(resolved_triple(
                f.resolve(unqueried(add("f.cpp", {prefixed_clang_cl.c_str(), "/arm64EC", "/c"}))))
                .starts_with("arm64ec-pc-windows-msvc"));
}

};  // ZEST_SUITE(CLTests)

}  // namespace

}  // namespace clice::testing
