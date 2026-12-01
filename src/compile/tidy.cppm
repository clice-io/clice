module clice:compile.tidy;

import :compile.compilation;
import :compile.diagnostic;
import :support.prelude;
import :syntax.token;

namespace clice::tidy {

/// A place in a configuration file, a byte range of its text, and what is
/// wrong there.
struct ConfigIssue {
    std::string path;

    /// The hash of the file's bytes (vfs::content_hash) the range is in.
    std::uint64_t hash = 0;

    LocalSourceRange range;

    std::string message;
};

/// A configuration file a resolution parsed.
struct ConfigText {
    std::string path;

    /// The hash of its bytes (vfs::content_hash).
    std::uint64_t hash = 0;

    /// Its text (vfs::without_bom).
    std::string text;
};

/// The effective clang-tidy configuration for a file, and the places the
/// resolution looked for a .clang-tidy: those it read, by the hash of
/// their bytes, and those it found none at — a change at any of them can
/// change the configuration.
struct TidyResolution {
    TidyParams params;
    std::vector<ReportedInput> files;

    /// Why a configuration file on the way did not parse, as clang-tidy
    /// reports it, or names an extension clang-tidy cannot read; the
    /// resolution reads on past it as clang-tidy does.
    std::string error;

    /// The places in the configuration files `error` points at.
    std::vector<ConfigIssue> locations;

    /// Each configuration file parsed, nearest first.
    std::vector<ConfigText> texts;
};

/// Resolve the effective clang-tidy configuration for `file` from its
/// nearest .clang-tidy files (clang-tidy's own search and inheritance
/// semantics). Files without any configuration resolve to empty checks —
/// the consumer's default set applies.
TidyResolution resolve_tidy_params(llvm::StringRef file);

/// The warnings the checks of a compile under `resolution`'s
/// configuration gave about it (CompilationUnit::tidy_config_warnings),
/// each where the nearest configuration file holding one first names the
/// check's option the warning quotes, else the check, else at the nearest
/// file's top.
std::vector<ConfigIssue> locate_warnings(const TidyResolution& resolution,
                                         llvm::ArrayRef<ConfigWarning> warnings);

/// The checks `params` enables that the editor shape runs only under
/// TidyParams::slow_checks: those not known to be fast enough to run on
/// every edit, the slow and the never measured.
std::vector<std::string> slow_checks(const TidyParams& params);

/// The plan's compilation-affecting args, at clang-tidy's own places on the
/// driver command: extra_args_before prepend right after the binary name,
/// extra_args append at the end, removed_args are taken out of it. Applied
/// BEFORE toolchain resolution, so the driver itself interprets
/// pass-throughs and driver-only options (-Wp,, -Xpreprocessor,
/// --target) when it produces the cc1 line.
struct CommandExtraArgs {
    std::vector<std::string> prepend;
    std::vector<std::string> append;
    std::vector<std::string> remove;
};

/// The command-affecting args of `params`. -W warning flags among the extra
/// args are withheld — they reach the diagnostics engine through
/// apply_warning_options, where the Checks gate applies; on the command
/// they would bypass it. -Wp,/-Wl,/-Wa, are driver pass-throughs, not
/// warning flags, and stay in.
CommandExtraArgs command_extra_args(const TidyParams& params);

/// The clang-tidy pass over one compile.
class ClangTidyChecker {
public:
    /// The context of the clang-tidy checker.
    clang::tidy::ClangTidyContext context;

    /// A batch run's findings, the checks' and the compiler's, kept or left
    /// out as clang-tidy keeps them (see configure).
    clang::tidy::ClangTidyDiagnosticConsumer findings{context};

    /// The engine the checks report through in a batch run (see
    /// configure); the compiler's otherwise.
    std::unique_ptr<clang::DiagnosticsEngine> engine;

    /// The instances of checks that are enabled for the current Language.
    std::vector<std::unique_ptr<clang::tidy::ClangTidyCheck>> checks;

    /// See CompilationUnit::tidy_config_warnings.
    std::vector<ConfigWarning> config_warnings;

    /// The match finder to run clang-tidy on ASTs.
    clang::ast_matchers::MatchFinder finder;

    /// See configure.
    bool batch = false;

    /// The check names the unit's diagnostics borrow.
    llvm::BumpPtrAllocator allocator;
    llvm::StringSaver names{allocator};

    ClangTidyChecker(std::unique_ptr<clang::tidy::ClangTidyOptionsProvider> provider,
                     clang::ast_matchers::MatchFinder::MatchFinderOptions options);

    /// The editor shape's level for a diagnostic: Ignored when a suppression
    /// comment in the focus file or a system macro hides it, or for a
    /// warning about the configuration (config_warnings has it), Error for
    /// a warning WarningsAsErrors names.
    clang::DiagnosticsEngine::Level adjust_level(clang::DiagnosticsEngine::Level level,
                                                 const clang::Diagnostic& diag);

    /// Name a check's diagnostic after its check, in the editor shape.
    void adjust_diag(Diagnostic& diag);
};

/// Configure clang-tidy over the compile `instance` runs. The batch shape
/// is clang-tidy's own: every configured check over the whole TU, and
/// clang-tidy's consumer collecting the findings, which applies the
/// suppression comments, the header filters and the Checks a compiler
/// warning needs to be a finding. Otherwise the editor shape, clangd's:
/// checks classified fast only unless TidyParams::slow_checks, minus those
/// unusable on code mid-edit, over the focus file's top-level
/// declarations, suppression comments read there only, and the warnings
/// the checks give about the configuration kept apart from the compile's
/// (config_warnings). `preamble_bound` is how much of the focus file's
/// text the consumed PCH's preamble holds, 0 for none, and
/// `preamble_inactive` its inactive regions (flat begin/end offset pairs),
/// whose `#include`s the preamble replay skips.
std::unique_ptr<ClangTidyChecker> configure(CompilationUnit& unit,
                                            clang::CompilerInstance& instance,
                                            const TidyParams& params,
                                            bool batch,
                                            std::uint32_t preamble_bound,
                                            llvm::ArrayRef<std::uint32_t> preamble_inactive);

}  // namespace clice::tidy
