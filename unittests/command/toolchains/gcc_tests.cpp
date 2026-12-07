module clice;

import :command.edit;
import :command.search_config;
import :command.table;
import :command.toolchains.gcc;
import :compile.compilation;
import :syntax.include_resolver;
import :unittests.utils;
import :unittests.utils.toolchain_fixture;
import :vfs.dir_cache;
import :vfs.file_system;
import :vfs.path;

namespace clice::testing {

namespace {

using namespace std::literals;

ZEST_SUITE(GCCTests, ToolchainFixture) {

/// Ubuntu 24.04's g++ 13, as `g++ -E -dM -v -x c++ query.cpp` prints it.
constexpr static llvm::StringRef ubuntu_gxx = R"(Using built-in specs.
COLLECT_GCC=g++
Target: x86_64-linux-gnu
Thread model: posix
gcc version 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.1)
 /usr/libexec/gcc/x86_64-linux-gnu/13/cc1plus -E -quiet -v -imultiarch x86_64-linux-gnu -D_GNU_SOURCE /tmp/query.cpp -mtune=generic -march=x86-64 -fasynchronous-unwind-tables -fstack-protector-strong -Wformat -Wformat-security -fstack-clash-protection -fcf-protection -dM -dumpbase query.cpp -dumpbase-ext .cpp
ignoring nonexistent directory "/usr/include/x86_64-linux-gnu/c++/13"
#include "..." search starts here:
#include <...> search starts here:
 /usr/include/c++/13
 /usr/include/c++/13/backward
 /usr/lib/gcc/x86_64-linux-gnu/13/include
 /usr/local/include
 /usr/include/x86_64-linux-gnu
 /usr/include
End of search list.
COMPILER_PATH=/usr/libexec/gcc/x86_64-linux-gnu/13/:/usr/libexec/gcc/x86_64-linux-gnu/
LIBRARY_PATH=/usr/lib/gcc/x86_64-linux-gnu/13/:/usr/lib/gcc/x86_64-linux-gnu/13/../../../x86_64-linux-gnu/:/lib/x86_64-linux-gnu/
COLLECT_GCC_OPTIONS='-E' '-dM' '-v' '-shared-libgcc' '-mtune=generic' '-march=x86-64')";

ZEST_CASE(GCCJob) {
    auto output = parse_gcc_style_output(R"(#define __cplusplus 201703L
#define __GNUC__ 13)",
                                         ubuntu_gxx);
    ZEXPECT(output.clang_job.empty());
    ZEXPECT(output.target == "x86_64-linux-gnu");

    std::vector<std::string> options = {"-D_GNU_SOURCE",
                                        "-mtune=generic",
                                        "-march=x86-64",
                                        "-fasynchronous-unwind-tables",
                                        "-fstack-protector-strong",
                                        "-fstack-clash-protection",
                                        "-fcf-protection"};
    ZEXPECT(output.gcc_options == options);

    ZASSERT(output.search_dirs.size() == std::size_t(6));
    ZEXPECT(output.search_dirs[1].path == "/usr/include/c++/13/backward");
    ZEXPECT(output.private_dir == std::optional<std::size_t>(2));
    ZEXPECT(output.standard == "gnu++17");
}

ZEST_CASE(SplitMacroOptions) {
    /// GCC hands its job the -D and -U of its own command line split from
    /// their values: Nix's compiler wrapper adds some to every command.
    constexpr llvm::StringRef err = R"(Target: x86_64-unknown-linux-gnu
 /nix/store/8sjgd7q3mdks1rb7rbcv0sallhvrhai5-gcc-15.3.0/libexec/gcc/x86_64-unknown-linux-gnu/15.3.0/cc1plus -E -quiet -v -D_GNU_SOURCE -U _FORTIFY_SOURCE -D _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST -U _FORTIFY_SOURCE -D _FORTIFY_SOURCE=3 -idirafter /nix/store/lbjwxax9n0457lgd83rqwpd1l9lgfl7r-glibc-2.42-84-dev/include /dev/null -o /dev/null -mtune=generic -march=x86-64 -fstack-protector-strong -O2 -dM -dumpbase null)";
    auto output = parse_gcc_style_output("#define __cplusplus 201703L", err);
    std::vector<std::string> options = {"-D_GNU_SOURCE",
                                        "-U_FORTIFY_SOURCE",
                                        "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
                                        "-U_FORTIFY_SOURCE",
                                        "-D_FORTIFY_SOURCE=3",
                                        "-mtune=generic",
                                        "-march=x86-64",
                                        "-fstack-protector-strong"};
    ZEXPECT(output.gcc_options == options);

    auto trailing = parse_gcc_style_output("", " /usr/libexec/gcc/cc1plus -E -D_GNU_SOURCE -D");
    ZEXPECT(trailing.gcc_options == std::vector<std::string>{"-D_GNU_SOURCE"});
}

ZEST_CASE(MultilibPrivateDir) {
    /// A multilib variant's library directory comes first in LIBRARY_PATH;
    /// the private include directory sits beside GCC's own.
    constexpr llvm::StringRef err = R"(Target: arm-none-eabi
 /usr/lib/gcc/arm-none-eabi/13.2.1/cc1 -E -isystem /usr/include/newlib/nano -quiet -v -imultilib thumb/v7e-m+fp/hard -D__USES_INITFINI__ /tmp/query.c -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -mlibarch=armv7e-m+fp -march=armv7e-m+fp -dM
#include <...> search starts here:
 /usr/include/newlib/nano
 /usr/lib/gcc/arm-none-eabi/13.2.1/include
 /usr/lib/gcc/arm-none-eabi/13.2.1/include-fixed
 /usr/lib/gcc/arm-none-eabi/13.2.1/../../../arm-none-eabi/include
End of search list.
LIBRARY_PATH=/usr/lib/gcc/arm-none-eabi/13.2.1/thumb/v7e-m+fp/hard/:/usr/lib/gcc/arm-none-eabi/13.2.1/:/usr/lib/gcc/arm-none-eabi/13.2.1/../../../arm-none-eabi/lib/)";
    auto output = parse_gcc_style_output("#define __STDC_VERSION__ 201710L", err);
    ZEXPECT(output.private_dir == std::optional<std::size_t>(1));
    ZEXPECT(ranges::contains(output.gcc_options, "-D__USES_INITFINI__"));
    ZEXPECT(ranges::contains(output.gcc_options, "-mthumb"));
    ZEXPECT(output.standard == "gnu17");
}

/// MinGW's LIBRARY_PATH separates Windows paths with `;`, which reach
/// clice on Windows alone.
ZEST_CASE(MinGWPrivateDir, skip = !Windows) {
    /// Classic MinGW spells one directory two ways: with backslashes and
    /// `bin/..` in the search list, with forward slashes in LIBRARY_PATH.
    constexpr llvm::StringRef err = R"(Target: mingw32
 c:/mingw/bin/../libexec/gcc/mingw32/6.3.0/cc1plus.exe -E -quiet -v -iprefix c:\mingw\bin\../lib/gcc/mingw32/6.3.0/ query.cpp -mtune=generic -march=i586 -dM
#include <...> search starts here:
 c:\mingw\bin\../lib/gcc/mingw32/6.3.0/include/c++
 c:\mingw\bin\../lib/gcc/mingw32/6.3.0/include
 c:\mingw\bin\../lib/gcc/mingw32/6.3.0/../../../../include
End of search list.
LIBRARY_PATH=c:/mingw/bin/../lib/gcc/mingw32/6.3.0/;c:/mingw/bin/../lib/gcc/;c:/mingw/bin/../lib/gcc/mingw32/6.3.0/../../../)";
    auto output = parse_gcc_style_output("#define __cplusplus 201402L", err);
    std::vector<std::string> options = {"-mtune=generic", "-march=i586"};
    ZEXPECT(output.gcc_options == options);
    ZEXPECT(output.private_dir == std::optional<std::size_t>(1));
}

ZEST_CASE(CygwinPrivateDir) {
    /// Cygwin's GCC on Windows lists POSIX paths, separated as on POSIX.
    constexpr llvm::StringRef err = R"(Target: x86_64-pc-cygwin
 /usr/lib/gcc/x86_64-pc-cygwin/14/cc1.exe -E -quiet -v -idirafter /usr/lib/gcc/x86_64-pc-cygwin/14/../../../../include/w32api C:\andes\empty.c -mtune=generic -march=x86-64 -dM
#include <...> search starts here:
 /usr/lib/gcc/x86_64-pc-cygwin/14/include
 /usr/include
 /usr/lib/gcc/x86_64-pc-cygwin/14/../../../../include/w32api
End of search list.
LIBRARY_PATH=/usr/lib/gcc/x86_64-pc-cygwin/14/:/usr/lib/gcc/x86_64-pc-cygwin/14/../../../../x86_64-pc-cygwin/lib/:/usr/lib/gcc/x86_64-pc-cygwin/14/../../../:/lib/:/usr/lib/)";
    auto output = parse_gcc_style_output("#define __STDC_VERSION__ 201710L", err);
    ZEXPECT(output.gcc_job == "/usr/lib/gcc/x86_64-pc-cygwin/14/cc1.exe");
    ZEXPECT(output.target == "x86_64-pc-cygwin");
    ZASSERT(output.search_dirs.size() == std::size_t(3));
    ZEXPECT(output.private_dir == std::optional<std::size_t>(0));
}

ZEST_CASE(FrameworkDir) {
    /// clang marks a framework directory in the list it prints.
    constexpr llvm::StringRef err = R"(Target: arm64-apple-darwin24.6.0
#include <...> search starts here:
 /Library/Developer/CommandLineTools/usr/lib/clang/17/include
 /Library/Developer/CommandLineTools/SDKs/MacOSX15.sdk/usr/include
 /Library/Developer/CommandLineTools/SDKs/MacOSX15.sdk/System/Library/Frameworks (framework directory)
End of search list.)";
    auto output = parse_gcc_style_output("", err);
    ZASSERT(output.search_dirs.size() == std::size_t(3));
    ZEXPECT(!output.search_dirs[1].framework);
    ZEXPECT(output.search_dirs[2].framework);
    ZEXPECT(output.search_dirs[2].path ==
            "/Library/Developer/CommandLineTools/SDKs/MacOSX15.sdk/System/Library/Frameworks");
    /// No LIBRARY_PATH names a private directory, and no macros a standard.
    ZEXPECT(!output.private_dir);
    ZEXPECT(output.standard.empty());
}

ZEST_CASE(ClangJob) {
    /// `-v` prints the job unquoted but for the program; the GCC
    /// fields stay empty.
    constexpr llvm::StringRef err = R"(Apple clang version 17.0.0 (clang-1700.0.13.5)
Target: arm64-apple-darwin24.6.0
 "/Library/Developer/CommandLineTools/usr/bin/clang" -cc1 -triple arm64-apple-macosx15.0.0 -E -dM -v -isysroot /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk -o - -x c++ /tmp/query.cpp
clang -cc1 version 17.0.0 (clang-1700.0.13.5) default target arm64-apple-darwin24.6.0
#include <...> search starts here:
 /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/include/c++/v1
End of search list.)";
    auto output = parse_gcc_style_output("#define __cplusplus 201402L", err);
    std::vector<std::string> job = {"/Library/Developer/CommandLineTools/usr/bin/clang",
                                    "-cc1",
                                    "-triple",
                                    "arm64-apple-macosx15.0.0",
                                    "-E",
                                    "-dM",
                                    "-v",
                                    "-isysroot",
                                    "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk",
                                    "-o",
                                    "-",
                                    "-x",
                                    "c++",
                                    "/tmp/query.cpp"};
    ZEXPECT(output.clang_job == job);
    ZEXPECT(output.gcc_job.empty());
    ZEXPECT(output.gcc_options.empty());
    ZEXPECT(output.standard == "gnu++14");
}

ZEST_CASE(IntelSYCLHostJob) {
    // icpx's host job, printed after its device job, without the
    // integration header and footer the device job wrote to the query's
    // temporary directory.
    auto driver =
        fake_gcc("icpx",
                 std::format(
                     R"("{0}" "-cc1" "-triple" "spir64-unknown-unknown" "-fsycl-is-device" query.cpp
"{0}" "-cc1" "-triple" "x86_64-unknown-linux-gnu" "-fsycl-is-host" "-include-internal-header" "/tmp/icpx/header.h" "-dependency-filter" "/tmp/icpx/header.h" "-include-internal-footer" "/tmp/icpx/footer.h" "-dependency-filter" "/tmp/icpx/footer.h" query.cpp)",
                     host_path("/opt/intel/oneapi/compiler/2026.2/bin/compiler/clang")));
    auto argv = f.resolve(add("a.cpp", {driver.c_str(), "-fsycl", "-c"}));
    ZEXPECT(adjacent(argv, "-triple", "x86_64-unknown-linux-gnu"));
    ZEXPECT(!contains(argv, "-fsycl-is-device"));
    ZEXPECT(!contains(argv, "-include"));
}

ZEST_CASE(OldSYCLHostJob) {
    // Before oneAPI 2025.1 the host job includes them with -include and
    // -include-footer; the command's own forced include stays.
    auto driver =
        fake_gcc("icpx",
                 std::format(
                     R"("{0}" "-cc1" "-triple" "spir64-unknown-unknown" "-fsycl-is-device" query.cpp
"{0}" "-cc1" "-triple" "x86_64-unknown-linux-gnu" "-include" "/tmp/icpx/header.h" "-dependency-filter" "/tmp/icpx/header.h" "-include-footer" "/tmp/icpx/footer.h" "-dependency-filter" "/tmp/icpx/footer.h" "-fsycl-is-host" query.cpp)",
                     host_path("/opt/intel/oneapi/compiler/2025.0/bin/compiler/clang")));
    auto own = tmp.path("own.h");
    auto argv = f.resolve(add("a.cpp", {driver.c_str(), "-fsycl", "-include", own.c_str(), "-c"}));
    ZEXPECT(!contains(argv, "/tmp/icpx/header.h"));
    ZEXPECT(!contains(argv, "-footer"));
    ZEXPECT(adjacent(argv, "-include", own));
}

ZEST_CASE(StandardFromMacros) {
    auto standard = [](llvm::StringRef macros) {
        return parse_gcc_style_output(macros, "").standard;
    };
    /// GCC 15's C default, and a value between two standards: GCC 13's
    /// -std=c++2b reports 202100L.
    ZEXPECT(standard("#define __STDC_VERSION__ 202311L") == "gnu23");
    ZEXPECT(standard("#define __cplusplus 202100L") == "gnu++23");
    ZEXPECT(standard("#define __cplusplus 199711L") == "gnu++98");
    ZEXPECT(standard(R"(#define __STRICT_ANSI__ 1
#define __cplusplus 201703L)") == "c++17");
    ZEXPECT(standard("#define __cplusplus 202400L") == "gnu++26");
    ZEXPECT(standard("#define __cplusplus 202700L") == "gnu++2d");
    ZEXPECT(standard("#define __STDC_VERSION__ 202500L") == "gnu2y");
    /// Neither: an assembler input, which no -std fits.
    ZEXPECT(standard("#define __ASSEMBLER__ 1").empty());
    /// OpenCL C predefines C99's macros, but takes no -std.
    ZEXPECT(standard(R"(#define __OPENCL_C_VERSION__ 120
#define __STDC_VERSION__ 199901L
#define __STRICT_ANSI__ 1)")
                .empty());
}

ZEST_CASE(RISCVTargetWidth) {
    /// xPack's and MounRiver's GCCs name a RISC-V target of no width, which
    /// clang cannot read, nor any -march for it: GCC's macros name the width.
    auto none = parse_gcc_style_output("#define __riscv_xlen 32\n", "Target: riscv-none-elf\n");
    ZEXPECT(none.target == "riscv32-none-elf");
    auto embed = parse_gcc_style_output("#define __riscv_xlen 64", "Target: riscv-none-embed");
    ZEXPECT(embed.target == "riscv64-none-embed");
    auto wch = parse_gcc_style_output("#define __riscv_xlen 32", "Target: riscv32-wch-elf");
    ZEXPECT(wch.target == "riscv32-wch-elf");
}

ZEST_CASE(RISCVTargetFeatures) {
    auto driver =
        fake_driver("riscv-none-elf-gcc",
                    std::format(R"(echo 'Target: riscv-none-elf' >&2
echo ' {} -E -quiet query.c -march=rv32imac_zicsr -mabi=ilp32 -dM' >&2
echo '#define __riscv_xlen 32'
)",
                                host_path("/opt/xpack/libexec/gcc/riscv-none-elf/15.2.0/cc1")));
    auto argv = f.resolve(add("a.c", {driver.c_str(), "-c"}));
    ZEXPECT(adjacent(argv, "-target-feature", "+a"));
    ZEXPECT(adjacent(argv, "-target-abi", "ilp32"));
}

ZEST_CASE(NoCompilerJob) {
    /// A driver that is neither GCC nor clang (Intel's icc).
    auto ref = add("a.cpp", {fake_driver("icc", "").c_str()});
    ZEXPECT(llvm::StringRef(f.failure(ref)).contains("runs no compiler job"));
}

ZEST_CASE(ClangJobKeepsStandard) {
    auto driver = fake_clang(clang_job);
    auto argv = f.resolve(add("a.cpp", {driver.c_str(), "-std=c++23"}));
    ZEXPECT(contains(argv, "-std=c++23"));
    ZEXPECT(!contains(argv, "-std=gnu++14"));
}

ZEST_CASE(DeferralAskedThroughXclang) {
    /// An MSVC target's default template deferral stays only when the
    /// command asks for it, to the driver or to cc1.
    auto driver = fake_clang(
        clang_job_of(R"("-cc1" "-triple" "x86_64-pc-windows-msvc" "-fdelayed-template-parsing")"));
    ZEXPECT(!contains(f.resolve(add("a.cpp", {driver.c_str()})), "-fdelayed-template-parsing"));
    auto asked = f.resolve(add("b.cpp", {driver.c_str(), "-Xclang", "-fdelayed-template-parsing"}));
    ZEXPECT(contains(asked, "-fdelayed-template-parsing"));
}

ZEST_CASE(UniversalBuildFirstArch) {
    /// clang refuses to preprocess for two architectures at once.
    auto driver = fake_driver("clang++",
                              std::format(R"(case " $* " in
*" -arch "*" -arch "*)
  echo "clang++: error: cannot use 'cpp-output' output with multiple -arch options" >&2
  exit 1 ;;
esac
echo ' "{}" "-cc1" "-triple" "arm64-apple-macosx15.0.0" "-E"' >&2
)",
                                          host_path("/usr/bin/clang")));
    auto argv = f.resolve(add("a.cpp", {driver.c_str(), "-arch", "arm64", "-arch", "x86_64"}));
    ZEXPECT(adjacent(argv, "-triple", "arm64-apple-macosx15.0.0"));
}

ZEST_CASE(GCCSetsUpClang) {
    /// A GCC whose output names its target, a macro of its specs, a CPU
    /// clang does not know, and a search list with its private include
    /// directory.
    auto driver = fake_gcc("x86_64-linux-gnu-g++",
                           std::format(R"(Target: x86_64-linux-gnu
 {4} -E -quiet -v -D_REENTRANT query.cpp -mtune=intel -march=x86-64 -dM
#include <...> search starts here:
 {0}
 {1}
 {2}
End of search list.
LIBRARY_PATH={3}/)",
                                       tmp.path("gcc/include/c++"),
                                       tmp.path("gcc/13/include"),
                                       tmp.path("sysroot/usr/include"),
                                       tmp.path("gcc/13"),
                                       host_path("/usr/libexec/gcc/x86_64-linux-gnu/13/cc1plus")));
    auto argv = f.resolve(add("a.cpp", {driver.c_str(), "-c", "-g"}));

    ZEXPECT(adjacent(argv, "-triple", "x86_64-unknown-linux-gnu"));
    ZEXPECT(adjacent(argv, "-D", "_REENTRANT"));
    ZEXPECT(adjacent(argv, "-target-cpu", "x86-64"));
    ZEXPECT(!contains(argv, "intel"));
    /// The command names no standard: the one GCC compiles in.
    ZEXPECT(contains(argv, "-std=gnu++14"));
    /// Debug info stays out of the parse.
    ZEXPECT(!ranges::any_of(argv, [](llvm::StringRef arg) {
        return arg.starts_with("-debug-info-kind");
    }));

    /// GCC's list in GCC's order, clang's builtin headers right before
    /// GCC's own, and nothing of clang's own idea of the system headers.
    std::vector<std::string> dirs;
    for(std::size_t i = 0; i + 1 < argv.size(); i += 1) {
        if(argv[i] == "-internal-isystem"sv || argv[i] == "-internal-externc-isystem"sv) {
            dirs.push_back(argv[i + 1]);
        }
    }
    std::vector<std::string> expected = {tmp.path("gcc/include/c++"),
                                         path::join(resource_dir(), "include"),
                                         tmp.path("gcc/13/include"),
                                         tmp.path("sysroot/usr/include")};
    ZEXPECT(dirs == expected);
}

ZEST_CASE(GCCSplitMacroOptions) {
    /// Split -D and -U from GCC's job reach clang in order, ahead of the
    /// command's own macro options so the command overrides them.
    auto driver = fake_gcc(
        "g++",
        std::format(
            R"(Target: x86_64-unknown-linux-gnu
 {} -E -quiet -v -D_GNU_SOURCE -D _DROPPED=1 -U _DROPPED -U _FORTIFY_SOURCE -D _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST -U _FORTIFY_SOURCE -D _FORTIFY_SOURCE=3 query.cpp -mtune=generic -march=x86-64 -dM)",
            host_path("/nix/store/gcc-15/libexec/gcc/x86_64-unknown-linux-gnu/15/cc1plus")));

    tmp.touch("a.cpp", R"(#if _FORTIFY_SOURCE != 3
#error wrong fortify level
#endif
#ifndef _LIBCPP_HARDENING_MODE
#error missing hardening mode
#endif
#ifdef _DROPPED
#error undef did not take effect
#endif
)");
    auto argv = f.resolve(add("a.cpp", {driver.c_str(), "-c"}));
    ZEXPECT(adjacent(argv, "-U", "_FORTIFY_SOURCE"));
    ZEXPECT(adjacent(argv, "-D", "_FORTIFY_SOURCE=3"));
    ZEXPECT(adjacent(argv, "-D", "_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST"));
    auto unit = clice::compile({
        .kind = CompilationKind::Content,
        .input = {.arguments = {argv.begin(), argv.end()}, .directory = tmp.root},
    });
    ZASSERT(unit->completed());
    ZEXPECT(unit->diagnostics().empty());

    tmp.touch("b.cpp", R"(#if _FORTIFY_SOURCE != 0
#error command override did not win
#endif
)");
    auto overridden =
        f.resolve(add("b.cpp", {driver.c_str(), "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=0", "-c"}));
    auto overridden_unit = clice::compile({
        .kind = CompilationKind::Content,
        .input = {.arguments = {overridden.begin(), overridden.end()}, .directory = tmp.root},
    });
    ZASSERT(overridden_unit->completed());
    ZEXPECT(overridden_unit->diagnostics().empty());
}

ZEST_CASE(GCCSkipsClangConfig) {
    /// The configuration files of a clang installed beside a GCC (conda
    /// keeps its clang's `<triple>-clang++.cfg` next to its g++) configure
    /// that clang alone: clang's driver reading the GCC's command takes none
    /// of them, whether the GCC answers its query or not.
    for(llvm::StringRef mode: {"clang++", "g++", "clang", "gcc"}) {
        for(llvm::StringRef prefix: {"x86_64-unknown-linux-gnu-", "x86_64-linux-gnu-", ""}) {
            tmp.touch(std::format("{}{}.cfg", prefix, mode), "-DFROM_CLANG_CFG\n");
        }
    }
    tmp.touch("x86_64-unknown-linux-gnu.cfg", "-DFROM_CLANG_CFG\n");
    auto configured = [](llvm::ArrayRef<const char*> argv) {
        return ranges::any_of(argv,
                              [](llvm::StringRef arg) { return arg.contains("FROM_CLANG_CFG"); });
    };

    auto driver = fake_gcc("x86_64-linux-gnu-g++",
                           std::format(R"(Target: x86_64-linux-gnu
 {1} -E -quiet -v query.cpp -dM
#include <...> search starts here:
 {0}
End of search list.)",
                                       tmp.path("usr/include"),
                                       host_path("/usr/libexec/gcc/x86_64-linux-gnu/13/cc1plus")));
    ZEXPECT(!configured(f.resolve(add("a.cpp", {driver.c_str(), "-c"}))));

    auto unanswered = add("b.c", {tmp.c_path("x86_64-linux-gnu-gcc"), "-c"});
    ZEXPECT(!configured(f.read_as_clang(unanswered)));
}

ZEST_CASE(GCCFrameworkDirs) {
    /// Homebrew's GCC lists the SDK's framework directory as a plain one:
    /// it is searched as clang's driver searches it for the target.
    auto frameworks = tmp.path("sdk/System/Library/Frameworks");
    auto driver = fake_gcc(
        "g++-15",
        std::format(R"(Target: aarch64-apple-darwin24
 {2} -E -quiet -v query.cpp -mmacosx-version-min=15.0.0 -dM
#include <...> search starts here:
 {0}
 {1}
End of search list.)",
                    tmp.path("sdk/usr/include"),
                    frameworks,
                    host_path("/opt/homebrew/libexec/gcc/aarch64-apple-darwin24/15/cc1plus")));
    auto argv = f.resolve(add("a.cpp", {driver.c_str()}));
    ZEXPECT(adjacent(argv, "-internal-iframework", frameworks));
    ZEXPECT(adjacent(argv, "-internal-isystem", tmp.path("sdk/usr/include")));
    ZEXPECT(!adjacent(argv, "-internal-isystem", frameworks));
}

ZEST_CASE(GCCListsCommandDirs) {
    /// GCC lists the directories the command names among its own, which the
    /// clang job made for it searches already: a -iwithprefixbefore one
    /// stays a user directory, ahead of the system ones.
    auto prefixed = tmp.path("prefix/inc");
    auto driver = fake_gcc("g++",
                           std::format(R"(Target: x86_64-linux-gnu
 {2} -E -quiet -v query.cpp -dM
#include <...> search starts here:
 {0}
 {1}
End of search list.)",
                                       prefixed,
                                       tmp.path("usr/include"),
                                       host_path("/usr/libexec/gcc/x86_64-linux-gnu/13/cc1plus")));
    auto prefix = tmp.path("prefix") + "/";
    auto ref =
        add("a.cpp", {driver.c_str(), "-iprefix", prefix.c_str(), "-iwithprefixbefore", "inc"});
    ZASSERT(f.toolchain.resolve(ref.command, ref.language));
    auto search = f.toolchain.search_config(ref);
    auto found = ranges::find(search.dirs, Spelling::absolute(prefixed).str(), &SearchDir::path);
    ZASSERT(found != search.dirs.end());
    ZEXPECT(static_cast<unsigned>(found - search.dirs.begin()) < search.system_start_idx);
}

ZEST_CASE(OlderFrontendDirs) {
    /// A clang older than clice's whose frontend sets up some of the search
    /// list itself, which its job does not name: Apple clang 17's framework
    /// directory, and a target's whole list (FreeBSD's before clang 16),
    /// its builtin headers among it. They follow the job's own, the builtin
    /// headers clice's; a directory the job names stays once.
    auto resource = tmp.path("clang-15");
    tmp.mkdir("clang-15/include");
    auto driver = fake_gcc(
        "clang",
        std::format(
            R"(Target: x86_64-unknown-freebsd13
{5}
#include <...> search starts here:
 {1}
 {2}
 {0}/include
 {3}
 {4} (framework directory)
End of search list.)",
            resource,
            tmp.path("c++/v1"),
            tmp.path("usr/local/include"),
            tmp.path("usr/include"),
            tmp.path("Frameworks"),
            clang_job_of(
                std::format(
                    R"("-cc1" "-triple" "x86_64-unknown-freebsd13" "-E" "-resource-dir" "{0}" "-internal-isystem" "{1}" "-x" "c++" "query.cpp")",
                    resource,
                    tmp.path("c++/v1")),
                host_path("/usr/bin/clang-15"))));
    auto argv = f.resolve(add("a.cpp", {driver.c_str()}));
    std::vector<std::string> dirs;
    for(std::size_t i = 0; i + 1 < argv.size(); i += 1) {
        if(llvm::StringRef(argv[i]).starts_with("-internal-")) {
            dirs.push_back(std::format("{} {}", argv[i], argv[i + 1]));
        }
    }
    std::vector<std::string> expected = {
        "-internal-isystem " + tmp.path("c++/v1"),
        "-internal-isystem " + tmp.path("usr/local/include"),
        "-internal-isystem " + path::join(resource_dir(), "include"),
        "-internal-isystem " + resource + "/include",
        "-internal-isystem " + tmp.path("usr/include"),
        "-internal-iframework " + tmp.path("Frameworks"),
    };
    ZEXPECT(dirs == expected);
}

ZEST_CASE(OlderFrontendNamedDirs) {
    /// A directory the job reaches under its sysroot or a prefix is the
    /// job's own, though the older frontend prints it composed; searched
    /// for frameworks too, it is that search the job leaves out.
    auto driver = fake_gcc(
        "clang",
        std::format(
            R"(Target: x86_64-apple-darwin23
{3}
#include <...> search starts here:
 {1}/inc
 {0}/usr/include
 {0}/System/Library/Frameworks
 {2}
 {0}/System/Library/Frameworks (framework directory)
End of search list.)",
            tmp.path("sdk"),
            tmp.path("prefix"),
            tmp.path("usr/local/include"),
            clang_job_of(
                std::format(
                    R"("-cc1" "-triple" "x86_64-apple-macosx14.0.0" "-E" "-isysroot" "{0}" "-iwithsysroot" "/usr/include" "-iwithsysroot" "/System/Library/Frameworks" "-iprefix" "{1}/" "-iwithprefixbefore" "inc" "-x" "c++" "query.cpp")",
                    tmp.path("sdk"),
                    tmp.path("prefix")),
                host_path("/usr/bin/clang-20"))));
    auto argv = f.resolve(add("a.cpp", {driver.c_str()}));
    std::vector<std::string> added;
    for(std::size_t i = 0; i + 1 < argv.size(); i += 1) {
        if(llvm::StringRef(argv[i]).starts_with("-internal-") &&
           llvm::StringRef(argv[i + 1]).starts_with(tmp.root)) {
            added.push_back(std::format("{} {}", argv[i], argv[i + 1]));
        }
    }
    std::vector<std::string> expected = {
        "-internal-isystem " + tmp.path("usr/local/include"),
        "-internal-iframework " + tmp.path("sdk") + "/System/Library/Frameworks",
    };
    ZEXPECT(added == expected);
}

ZEST_CASE(CSystemDirs) {
    /// clang's driver passes C_INCLUDE_PATH on as -c-isystem and
    /// CPLUS_INCLUDE_PATH as -cxx-isystem: a C file searches the first, as
    /// the job's own directory, ahead of the driver's.
    auto driver = fake_gcc(
        "clang",
        std::format(
            R"(Target: x86_64-unknown-linux-gnu
{3}
#include <...> search starts here:
 {0}
 {2}
End of search list.)",
            tmp.path("c"),
            tmp.path("cxx"),
            tmp.path("libc"),
            clang_job_of(std::format(
                R"("-cc1" "-triple" "x86_64-unknown-linux-gnu" "-E" "-internal-isystem" "{2}" "-c-isystem" "{0}" "-cxx-isystem" "{1}" "-x" "c" "query.c")",
                tmp.path("c"),
                tmp.path("cxx"),
                tmp.path("libc")))));
    auto ref = add("a.c", {driver.c_str(), "-c"});
    auto argv = f.resolve(ref);
    ZEXPECT(!adjacent(argv, "-internal-isystem", tmp.path("c")));
    std::vector<std::string> dirs;
    for(auto& dir: f.toolchain.search_config(ref).dirs) {
        if(llvm::StringRef(dir.path).starts_with(Spelling::absolute(tmp.root).str())) {
            dirs.push_back(dir.path);
        }
    }
    std::vector<std::string> expected = {
        Spelling::absolute(tmp.path("c")).str(),
        Spelling::absolute(tmp.path("libc")).str(),
    };
    ZEXPECT(dirs == expected);

    /// A C++ file's job carries C_INCLUDE_PATH too, which it does not search.
    auto cxx_driver = fake_gcc(
        "clang++",
        std::format(
            R"(Target: x86_64-unknown-linux-gnu
{2}
#include <...> search starts here:
 {1}
End of search list.)",
            tmp.path("c"),
            tmp.path("cxx"),
            clang_job_of(std::format(
                R"("-cc1" "-triple" "x86_64-unknown-linux-gnu" "-E" "-c-isystem" "{0}" "-cxx-isystem" "{1}" "-x" "c++" "query.cpp")",
                tmp.path("c"),
                tmp.path("cxx")))));
    auto cxx_ref = add("b.cpp", {cxx_driver.c_str(), "-c"});
    ZASSERT(f.toolchain.resolve(cxx_ref.command, cxx_ref.language));
    auto cxx_dirs = f.toolchain.search_config(cxx_ref).dirs | views::transform(&SearchDir::path);
    ZEXPECT(!ranges::contains(cxx_dirs, Spelling::absolute(tmp.path("c")).str()));
    ZEXPECT(ranges::contains(cxx_dirs, Spelling::absolute(tmp.path("cxx")).str()));
}

ZEST_CASE(GCCPrivateHeaders) {
    /// GCC's private include directory holds headers only GCC has, among
    /// GCC's versions of clang's builtin headers. A header only GCC has is
    /// found there; GCC's stdatomic.h is not, and neither is the C
    /// library's copy behind it, which GCC never reaches; GCC's limits.h
    /// goes on to the C library's, and so does clang's.
    tmp.touch("gcc/13/include/vendor_intrinsics.h", "int vendor_intrinsic(void);\n");
    tmp.touch("gcc/13/include/stdatomic.h", "#error GCC's stdatomic.h\n");
    tmp.touch("gcc/13/include/limits.h", "#include_next <limits.h>\n");
    tmp.touch("libc/include/stdatomic.h", "#error the C library's stdatomic.h\n");
    tmp.touch("libc/include/limits.h", "#define LIBC_LIMITS 1\n");
    tmp.touch("gcc/13/include/module.modulemap");
    tmp.touch("libc/include/module.modulemap");
    tmp.touch("a.c", R"(#include <vendor_intrinsics.h>
#include <stdatomic.h>
#include <limits.h>
atomic_int counter;
int load(void) {
    atomic_store(&counter, 1);
    return atomic_load(&counter) + vendor_intrinsic() + LIBC_LIMITS;
}
)");
    auto driver = fake_driver("riscv32-elf-gcc",
                              std::format(R"(cat >&2 <<'OUTPUT'
Target: riscv32-elf
 {3} -E -quiet -v query.c -march=rv32imac -mabi=ilp32 -dM
#include <...> search starts here:
 {0}
 {1}
End of search list.
LIBRARY_PATH={2}/
OUTPUT
echo '#define __STDC_VERSION__ 201710L'
)",
                                          tmp.path("gcc/13/include"),
                                          tmp.path("libc/include"),
                                          tmp.path("gcc/13"),
                                          host_path("/opt/libexec/gcc/riscv32-elf/13/cc1")));
    auto ref = add("a.c", {driver.c_str(), "-c"});
    ZASSERT(f.toolchain.resolve(ref.command, ref.language));
    auto rendered = f.toolchain.render(ref, f.db.files().spelling(ref.file));
    /// A module map is no header, which only #include_next reaches.
    ZEXPECT(rendered.hidden.hides(tmp.path("gcc/13/include/module.modulemap")));
    ZEXPECT(!rendered.hidden.hides(tmp.path("libc/include/module.modulemap")));
    auto unit = clice::compile({
        .kind = CompilationKind::Content,
        .input = {.arguments = {rendered.argv.begin(), rendered.argv.end()},
                  .directory = tmp.root,
                  .vfs = llvm::makeIntrusiveRefCnt<vfs::View>(std::move(rendered.hidden))},
    });
    ZASSERT(unit->completed());
    ZEXPECT(unit->diagnostics().empty());

    /// clice's own include search agrees with the compile.
    auto search = f.toolchain.search_config(ref);
    vfs::DirCache cache;
    vfs::Scope scope(cache);
    auto vendor = resolve_include("vendor_intrinsics.h", true, "", false, {}, search, scope);
    ZASSERT(vendor);
    ZEXPECT(fs::equivalent(vendor->path.str(), tmp.path("gcc/13/include/vendor_intrinsics.h"))
                .value_or(false));
    auto atomic = resolve_include("stdatomic.h", true, "", false, {}, search, scope);
    ZASSERT(atomic);
    ZEXPECT(fs::equivalent(atomic->path.str(), path::join(resource_dir(), "include", "stdatomic.h"))
                .value_or(false));
    ZEXPECT(!resolve_include("stdatomic.h", true, "", true, atomic->found_dir_idx, search, scope));
    auto limits = resolve_include("limits.h", true, "", false, {}, search, scope);
    ZASSERT(limits);
    auto next = resolve_include("limits.h", true, "", true, limits->found_dir_idx, search, scope);
    ZASSERT(next);
    ZEXPECT(fs::equivalent(next->path.str(), tmp.path("libc/include/limits.h")).value_or(false));
}

ZEST_CASE(GCCPrivateHeadersRespelled) {
    /// The command's own -isystem naming GCC's private include directory by
    /// a symlink or through `..` comes first in the search, by that
    /// spelling: GCC's versions of clang's builtin headers stay hidden.
    tmp.touch("gcc/13/include/stdatomic.h", "#error GCC's stdatomic.h\n");
    auto alias = tmp.path("alias");
    ZASSERT(!fs::create_directory_symlink(tmp.path("gcc/13/include"), alias));
    auto driver = fake_driver("riscv32-elf-gcc",
                              std::format(R"(cat >&2 <<'OUTPUT'
Target: riscv32-elf
 {2} -E -quiet -v query.c -march=rv32imac -mabi=ilp32 -dM
#include <...> search starts here:
 {0}
End of search list.
LIBRARY_PATH={1}/
OUTPUT
echo '#define __STDC_VERSION__ 201710L'
)",
                                          tmp.path("gcc/13/include"),
                                          tmp.path("gcc/13"),
                                          host_path("/opt/libexec/gcc/riscv32-elf/13/cc1")));
    std::string spellings[] = {alias, tmp.path("gcc/13/include/../include")};
    for(auto [i, spelled]: views::enumerate(spellings)) {
        auto file = std::format("{}.c", i);
        tmp.touch(file, "#include <stdatomic.h>\natomic_int counter;\n");
        auto ref = add(file, {driver.c_str(), "-isystem", spelled.c_str(), "-c"});
        ZASSERT(f.toolchain.resolve(ref.command, ref.language));
        auto rendered = f.toolchain.render(ref, f.db.files().spelling(ref.file));
        ZEXPECT(rendered.hidden.hides(path::join(spelled, "stdatomic.h")));
        auto unit = clice::compile({
            .kind = CompilationKind::Content,
            .input = {.arguments = {rendered.argv.begin(), rendered.argv.end()},
                      .directory = tmp.root,
                      .vfs = llvm::makeIntrusiveRefCnt<vfs::View>(std::move(rendered.hidden))},
        });
        ZASSERT(unit->completed());
        ZEXPECT(unit->diagnostics().empty());

        /// clice's own include search agrees with the compile.
        auto search = f.toolchain.search_config(ref);
        vfs::DirCache cache;
        vfs::Scope scope(cache);
        auto atomic = resolve_include("stdatomic.h", true, "", false, {}, search, scope);
        ZASSERT(atomic);
        ZEXPECT(
            fs::equivalent(atomic->path.str(), path::join(resource_dir(), "include", "stdatomic.h"))
                .value_or(false));
    }

    /// A directory of the sysroot names none of them.
    auto sysroot = add("sysroot.c", {driver.c_str(), "-isystem=/include", "-c"});
    ZEXPECT(f.toolchain.resolve(sysroot.command, sysroot.language));
}

ZEST_CASE(GCCTargetNames) {
    auto render = [&](llvm::StringRef target, llvm::StringRef options) {
        auto driver =
            fake_gcc(target.str() + "-g++",
                     std::format(R"(Target: {0}
 {2} -E -quiet -v query.cpp {1} -dM)",
                                 target,
                                 options,
                                 host_path(std::format("/usr/libexec/gcc/{}/13/cc1plus", target))));
        return f.resolve(add(target.str() + ".cpp", {driver.c_str(), "-c"}));
    };

    /// GCC's two-core tuning keeps its first core; an ABI name only GCC
    /// knows is dropped, one clang knows stays.
    auto arm = render("aarch64-linux-gnu", "-mcpu=cortex-a72.cortex-a53 -mabi=lp64");
    ZEXPECT(adjacent(arm, "-target-cpu", "cortex-a72"));
    ZEXPECT(!contains(arm, "lp64"));
    auto riscv = render("riscv32-unknown-elf", "-march=rv32imafc -mabi=ilp32f");
    ZEXPECT(adjacent(riscv, "-target-abi", "ilp32f"));
    /// A feature's own dot is no second core: single precision stays.
    auto m7 = render("arm-none-eabi", "-mcpu=cortex-m7+nofp.dp -mthumb -mfloat-abi=hard");
    ZEXPECT(adjacent(m7, "-target-feature", "+vfp2sp"));
    /// A CPU newer than clang's target table.
    auto x86 = render("x86_64-linux-gnu", "-march=clice-future-cpu");
    ZEXPECT(!contains(x86, "clice-future-cpu"));
    /// A vendor's RISC-V extension LLVM does not know goes, and the rest
    /// stay: as a command writes them, and as GCC's job versions them.
    auto wch = render("riscv32-wch-elf", "-march=rv32imc_zba_zbb_zbc_zbs_xw -mabi=ilp32");
    ZEXPECT(adjacent(wch, "-target-feature", "+m"));
    ZEXPECT(adjacent(wch, "-target-feature", "+zba"));
    auto andes = render("riscv32-elf",
                        "-march=rv32imc_xandes -march=rv32i2p0_m2p0_c2p0_xandes5p0 -mabi=ilp32");
    ZEXPECT(adjacent(andes, "-target-feature", "+m"));
    ZEXPECT(adjacent(andes, "-target-feature", "+c"));
    /// A vendor's extension glued to the letters before it, and letters
    /// running on after an underscore.
    auto glued = render("riscv32-none-elf", "-march=rv32imacxw -mabi=ilp32");
    ZEXPECT(adjacent(glued, "-target-feature", "+a"));
    auto run = render("riscv32-unknown-linux-gnu", "-march=rv32i_mac -mabi=ilp32");
    ZEXPECT(adjacent(run, "-target-feature", "+a"));
    ZEXPECT(adjacent(run, "-target-feature", "+c"));
    /// A version LLVM does not know, and an extension LLVM has only as
    /// experimental, which clang's driver takes only when asked to.
    auto thead = render("riscv64-unknown-elf", "-march=rv64gcv0p7_zicfilp_xtheadc -mabi=lp64d");
    ZEXPECT(adjacent(thead, "-target-feature", "+v"));
    ZEXPECT(adjacent(thead, "-target-feature", "+d"));
    ZEXPECT(!contains(thead, "+experimental-zicfilp"));
    /// A profile, which LLVM reads as it stands, with a vendor's extension
    /// or without.
    auto profile = render("riscv64-unknown-linux-gnu", "-march=rva22u64 -mabi=lp64d");
    ZEXPECT(adjacent(profile, "-target-feature", "+zba"));
    auto vendor = render("riscv64-linux-gnu", "-march=rva22u64_xw -mabi=lp64d");
    ZEXPECT(adjacent(vendor, "-target-feature", "+zba"));
}

ZEST_CASE(GCCSeesWrittenAliases) {
    /// clang reads these as aliases of options GCC names otherwise or not
    /// at all (`-flto=full`, `-ftrigraphs`), which GCC rejects.
    auto args = tmp.path("args");
    auto driver =
        fake_driver("riscv32-unknown-elf-gcc",
                    std::format(R"(printf '%s\n' "$@" > '{}'
echo 'Target: riscv32-unknown-elf' >&2
echo ' {} -E -quiet query.c -dM' >&2
)",
                                args,
                                host_path("/opt/riscv/libexec/gcc/riscv32-unknown-elf/15/cc1")));
    std::vector<const char*> written = {"-flto=auto", "-trigraphs"};
    auto command = written;
    command.insert(command.begin(), driver.c_str());
    command.push_back("-c");
    auto ref = add("a.c", command);
    f.resolve(ref);

    auto passed = vfs::read_text(args);
    ZASSERT(passed);
    llvm::SmallVector<llvm::StringRef> lines;
    llvm::StringRef(*passed).split(lines, '\n', -1, false);
    for(llvm::StringRef arg: written) {
        ZEXPECT(contains(lines, arg));
    }
    ZEXPECT(!contains(lines, "-ftrigraphs"));

    /// A rule's edit keeps what the command wrote.
    std::vector<CommandEdit> edits = {
        {.kind = CommandEdit::Kind::Append, .flags = {"-funsigned-char"}}
    };
    auto edited = ref;
    edited.command = apply_edits(f.commands, f.file_table, ref.command, {.edits = edits});
    f.resolve(edited);
    passed = vfs::read_text(args);
    ZASSERT(passed);
    lines.clear();
    llvm::StringRef(*passed).split(lines, '\n', -1, false);
    ZEXPECT(contains(lines, "-trigraphs"));
    ZEXPECT(!contains(lines, "-ftrigraphs"));

    /// Two names of one option are two queries: GCC may take one alone.
    auto clang_name = add("b.c", {driver.c_str(), "-ftrigraphs", "-c"});
    auto gcc_name = add("c.c", {driver.c_str(), "-trigraphs", "-c"});
    ZEXPECT(f.key(clang_name) != f.key(gcc_name));
}

ZEST_CASE(GCCMeaningsForClang) {
    /// GCC's -fmodules is its C++20 modules, which clang's C++20 has; to
    /// clang it would mean header modules. Warnings GCC makes errors stay
    /// warnings: clang warns of what GCC does not.
    auto driver =
        fake_driver("g++",
                    std::format(R"(echo 'Target: x86_64-linux-gnu' >&2
echo ' {} -E -quiet query.cpp -fmodules -dM' >&2
)",
                                host_path("/usr/libexec/gcc/x86_64-linux-gnu/15/cc1plus")));
    auto argv = f.resolve(
        add("a.cpp",
            {driver.c_str(), "-std=c++20", "-fmodules", "-Werror", "-Werror=shadow", "-c"}));
    ZEXPECT(!contains(argv, "-fmodules"));
    ZEXPECT(!contains(argv, "-Werror"));
    ZEXPECT(!contains(argv, "-Werror=shadow"));
    ZEXPECT(contains(argv, "-Wshadow"));

    /// The value of another option is that option's.
    argv = f.resolve(add("b.cpp", {driver.c_str(), "-Xpreprocessor", "-Werror", "-c"}));
    ZEXPECT(contains(argv, "-Werror"));

    /// Andes GCC's size levels, which clang refuses.
    argv = f.resolve(add("c.cpp", {driver.c_str(), "-Os2", "-c"}));
    ZEXPECT(contains(argv, "-Os"));
    ZEXPECT(!contains(argv, "-Os2"));
}

ZEST_CASE(CommandISAForClang) {
    /// The command's own -march, which GCC takes as written and clang
    /// without what LLVM does not know.
    auto driver =
        fake_driver("riscv32-wch-elf-gcc",
                    std::format(R"(echo 'Target: riscv32-wch-elf' >&2
echo ' {} -E -quiet query.c -dM' >&2
)",
                                host_path("/opt/wch/libexec/gcc/riscv32-wch-elf/15/cc1")));
    auto argv = f.resolve(
        add("a.c", {driver.c_str(), "-march=rv32imc_zba_zbb_zbc_zbs_xw", "-mabi=ilp32", "-c"}));
    ZEXPECT(adjacent(argv, "-target-feature", "+m"));
    ZEXPECT(adjacent(argv, "-target-feature", "+zbs"));
}

ZEST_CASE(GCCErrorReported) {
    /// GCC rejects an option before `-v` prints its version, the last line.
    auto driver = fake_driver("riscv32-unknown-elf-gcc", R"(echo 'Using built-in specs.' >&2
echo "riscv32-unknown-elf-gcc: error: unrecognized command-line option '-mclice-future'" >&2
echo 'Target: riscv32-unknown-elf' >&2
echo 'gcc version 15.2.0 (g5115c7e44-dirty)' >&2
exit 1
)");
    auto ref = add("a.c", {driver.c_str(), "-c"});
    auto failure = f.failure(ref);
    llvm::StringRef error = failure;
    ZEXPECT(error.contains("error: unrecognized command-line option '-mclice-future'"));
    ZEXPECT(!error.contains("gcc version"));
}

ZEST_CASE(GCCFailureRejected) {
    /// GCC prints its job and search list before its compile fails, but
    /// LIBRARY_PATH and the macros only after it succeeds.
    auto driver = fake_driver("g++", R"(echo 'Target: x86_64-linux-gnu' >&2
echo ' /usr/libexec/gcc/x86_64-linux-gnu/13/cc1plus -E -quiet -imacros missing.h query.cpp -dM' >&2
echo 'cc1plus: fatal error: missing.h: No such file or directory' >&2
echo 'compilation terminated.' >&2
exit 1
)");
    auto ref = add("a.cpp", {driver.c_str(), "-c"});
    ZEXPECT(llvm::StringRef(f.failure(ref)).contains("missing.h"));
}

};  // ZEST_SUITE(GCCTests)

}  // namespace

}  // namespace clice::testing
