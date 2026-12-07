module clice:command.toolchains.cl;

import :command.argument;
import :command.table;
import :command.toolchains.clang;
import :support.prelude;

namespace clice {

/// What cl or clang-cl tells when asked to preprocess (`/EP`)
/// `cl_query_source`: the -std value clang knows for the C++ standard it
/// compiles in, which `_MSVC_LANG` names whatever `/Zc:__cplusplus` says,
/// its version as `-fms-compatibility-version` takes it
/// (`_MSC_FULL_VER` 194435207 is 19.44.35207), and the target triple its
/// architecture macros name (`_M_IX86`, `_M_X64`/`_M_AMD64`, `_M_ARM64EC`,
/// `_M_ARM64`, `_M_ARM`). Each is empty when its macro is not defined: a C
/// input has no `_MSVC_LANG`.
struct CLOutput {
    std::string standard;

    std::string version;

    std::string target;
};

constexpr inline llvm::StringRef cl_query_source =
    "msvc_lang _MSVC_LANG\n"
    "msc_full_ver _MSC_FULL_VER\n"
    "m_ix86 _M_IX86\n"
    "m_x64 _M_X64\n"
    "m_amd64 _M_AMD64\n"
    "m_arm64ec _M_ARM64EC\n"
    "m_arm64 _M_ARM64\n"
    "m_arm _M_ARM\n";

/// Read the output cl wrote to stdout for `cl_query_source`.
CLOutput parse_cl_output(llvm::StringRef out);

/// The target triple implied by a cl.exe path in a Visual Studio toolset
/// layout (`<toolset>/bin/Host<host>/<arch>/cl.exe`), empty otherwise. Used
/// when cl cannot be queried (`query_toolchain = false` or fallback).
std::string cl_path_target(llvm::StringRef driver);

/// What clang's own driver is told for a command of cl or clang-cl beyond
/// its flags: the cl mode, and for a cl.exe in a toolset,
/// `<toolset>/bin/Host<arch>/<arch>/cl.exe`, that toolset. Without one,
/// clang takes the headers of the newest toolset installed, outside a
/// developer prompt (an editor started clice); in one, the `INCLUDE` it
/// sets, which naming a toolset would make clang ignore, lists the build's.
std::vector<std::string> cl_driver_mode(llvm::StringRef driver, CompilerFamily family);

/// The directory where the newest toolset Visual Studio installed keeps
/// `program`, cl or Visual Studio's own clang-cl, for this machine's
/// architecture; empty when there is none, or `program` is neither. A
/// developer prompt puts it on PATH, an editor that started clice outside
/// one does not.
std::string visual_studio_bin(llvm::StringRef program);

/// cl and clang-cl: asked to preprocess a file naming their macros, the
/// driver tells the C++ standard it compiles in — what `/std:c++latest`
/// means moves from one version to the next —, its target architecture,
/// and cl its version, where clang's own detection would take the newest
/// toolset installed. clang's own driver in cl mode then builds the job
/// for that target, standard and version. clang-cl's version is the one
/// that detection finds, from the toolset its flags select (`/winsysroot`),
/// as it does here.
async::task<std::expected<Job, std::string>> ask_cl(llvm::ArrayRef<std::string> args,
                                                    const Command& command,
                                                    llvm::StringRef input,
                                                    std::string cwd);

}  // namespace clice
