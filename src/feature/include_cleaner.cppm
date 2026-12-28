/// Unused and missing `#include` analysis for an open file, built on
/// `clang::include_cleaner` over the PCH's recorded preamble state and the
/// unit's parsed AST.

module clice:feature.include_cleaner;

import :compile.compilation;
import :compile.include_cleaner;
import :feature.diagnostics;
import :support.prelude;
import :syntax.token;

namespace clice::feature {

/// Effective include-cleaner configuration for one file's compile.
struct IncludeCleanerConfig {
    bool unused = false;
    bool missing = false;
    bool analyze_angled = false;
    std::vector<std::string> ignore;
    std::vector<std::string> angled_includes;
    std::vector<std::string> quoted_includes;

    bool enabled() const {
        return unused || missing;
    }
};

/// An `#include` directive in the focus file that no symbol uses directly.
struct UnusedInclude {
    /// `#include ...` logical line span without its trailing line break.
    LocalSourceRange range;

    /// Whole logical line to delete, line break included.
    LocalSourceRange remove_range;

    /// Edit adding an IWYU `keep` pragma recognized by `parseIWYUPragma`.
    TextReplacement keep_edit;

    /// Spelled header with its delimiters (`<vector>`, `"foo.h"`).
    std::string header;
};

/// A symbol used directly whose providing header is not directly included.
struct MissingInclude {
    /// Token span of the first reference to `symbol` in the focus file.
    LocalSourceRange range;

    /// Display name of the referenced symbol (e.g. `std::vector`).
    std::string symbol;

    /// Header spelling with delimiters applied (`<vector>`, `"foo.h"`).
    std::string spelling;

    /// Edit inserting `#include <spelling>` into the focus file.
    TextReplacement edit;
};

/// Findings of one include-cleaner pass on a compiled focus file, retained
/// alongside the AST so quick fixes need not walk the AST again.
struct IncludeCleanerResults {
    std::vector<UnusedInclude> unused;
    std::vector<MissingInclude> missing;

    bool empty() const {
        return unused.empty() && missing.empty();
    }
};

/// Run include-cleaner analysis over `unit`. `preamble` holds the preamble
/// PCH's recorded includes, macros and pragmas (null when no preamble PCH
/// was loaded); `base` holds any chained whole-file base PCH's pragmas.
auto analyze_includes(CompilationUnit& unit,
                      const IncludeCleanerConfig& config,
                      const include_cleaner::PreambleRecord* preamble = nullptr,
                      const include_cleaner::PreambleRecord* base = nullptr)
    -> IncludeCleanerResults;

/// Present `results` as diagnostics on the focus file.
auto include_cleaner_diagnostics(const IncludeCleanerResults& results)
    -> std::vector<FileDiagnostic>;

}  // namespace clice::feature
