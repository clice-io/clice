module clice:command.toolchains.clang;

import :command.argument;
import :support.prelude;

namespace clice {

/// A cc1 job as a driver runs it.
struct Job {
    /// The program, `-cc1`, then its arguments.
    std::vector<std::string> args;

    /// The search directories of `args` that hold another compiler's
    /// builtin headers, clang's own right before each: GCC's private
    /// include directory. clang's take the place of theirs (see
    /// Toolchain::Frontend::hidden).
    std::vector<std::string> shadowed;
};

/// The job clang's own driver builds for `args` (a driver, its flags and
/// the input) when run in `cwd`, the process's own when empty: its first
/// clang job, a SYCL compilation's host job. `target` is the driver's
/// default target triple when non-empty (overridden by config files and
/// command-line flags), else the host's. The errors the driver reports
/// though it builds one go to `errors`, else the log.
std::expected<Job, std::string> query_driver(llvm::ArrayRef<std::string> args,
                                             llvm::StringRef cwd,
                                             std::vector<std::string>* errors = nullptr,
                                             llvm::StringRef target = {});

/// `args` (a driver and its flags) as clang's own driver is handed them,
/// with `mode` (what the driver's name does not tell clang) ahead of the
/// command's own flags.
std::vector<std::string> clang_argv(llvm::ArrayRef<std::string> args,
                                    llvm::ArrayRef<std::string> mode);

/// The job clang's own driver builds for clang_argv(args, mode).
std::expected<Job, std::string> ask_clang(llvm::ArrayRef<std::string> args,
                                          llvm::ArrayRef<std::string> mode,
                                          llvm::StringRef cwd,
                                          llvm::StringRef target = {});

/// The CPU, tuning and ABI names clang's target for a triple knows. A name
/// it does not know fails the whole compile: GCC accepts names of its own
/// (`-mtune=intel`, `-mabi=lp64` on Darwin), and a newer external clang
/// knows newer CPUs.
class TargetNames {
public:
    explicit TargetNames(llvm::StringRef triple);

    /// Whether the target knows the name the cc1 option `id` gives
    /// (-target-cpu, -tune-cpu, -target-abi); true for any other option,
    /// and for a target clang does not know.
    bool knows(unsigned id, llvm::StringRef name);

private:
    clang::DiagnosticOptions diagnostic_options;

    clang::DiagnosticsEngine engine;

    /// The target keeps a pointer to its options.
    clang::TargetOptions target_options;

    llvm::IntrusiveRefCntPtr<clang::TargetInfo> target;
};

/// The first clang job a driver prints under `-v`, a SYCL compilation's
/// host job: its program, -cc1 and its arguments as printed. Empty when
/// there is none.
std::vector<std::string> parse_clang_job(llvm::StringRef output);

/// The -std value for the macros a driver predefines: `__cplusplus` names
/// the C++ standard, `__STDC_VERSION__` the C one, and `__STRICT_ANSI__`
/// tells the ISO mode from the GNU one. A value between two standards
/// (GCC's c++2b is 202100L) counts as the newer. Empty when neither names
/// a standard: an assembler input, or C89, the default of no GCC since 5.
std::string standard_from_macros(llvm::StringRef cplusplus,
                                 llvm::StringRef stdc_version,
                                 bool strict);

/// Whether `args` set the language standard in clang's spelling: `-std=`,
/// or through clang-cl's `/clang:` or `-Xclang`.
bool names_standard(llvm::ArrayRef<Arg> args);

/// The flags of a command of `family`, spelled as that family spells them,
/// as clang takes them when its compiler is not clang (GCC, cl, nvcc): the
/// warnings that compiler makes errors stay warnings, `-Werror` goes and
/// `-Werror=<group>` is `-W<group>`, since clang warns of what it does not
/// and its build never shows those as errors; GCC's `-fmodules` goes,
/// its C++20 modules, which clang's C++20 has, where to clang it would mean
/// header modules; Andes GCC's size levels (`-Os1`, `-Os2`) are `-Os`; and
/// what clang-cl ignores but cl defines macros for
/// becomes those macros: the runtime checks (`/RTC1`, `/GZ`) cl's
/// `__MSVC_RUNTIME_CHECKS`, `/sdl` its `_GUARDOVERFLOW_CRT_ALLOCATORS`,
/// `/guard:cf` its `_CONTROL_FLOW_GUARD` and `/utf-8` its `_UTF8`, the last of
/// `/sdl` and `/sdl-`, `/guard:cf` and `/guard:cf-` deciding. The flags of any
/// other family stay as they are.
std::vector<std::string> flags_for_clang(llvm::ArrayRef<std::string> flags, CompilerFamily family);

}  // namespace clice
