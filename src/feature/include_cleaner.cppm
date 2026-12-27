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
/// PCH's recorded includes and macro references (null when no preamble PCH
/// was loaded); `preamble_pragmas` already carries any base PCH and preamble
/// PCH pragmas injected for this compile.
auto analyze_includes(CompilationUnit& unit,
                      const IncludeCleanerConfig& config,
                      const PreambleIncludeData* preamble,
                      const clang::include_cleaner::PragmaIncludes& preamble_pragmas)
    -> IncludeCleanerResults;

/// Present `results` as diagnostics on the focus file.
auto include_cleaner_diagnostics(const IncludeCleanerResults& results)
    -> std::vector<FileDiagnostic>;

}  // namespace clice::feature
