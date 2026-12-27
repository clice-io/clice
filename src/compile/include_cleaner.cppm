/// Preprocessor and pragma recording for include-cleaner analysis, and its
/// serializable preamble representation carried across worker processes.

module clice:compile.include_cleaner;

import :support.prelude;

namespace clice {

class CompilationUnit;

/// One `#include` directive written in the focus file, as the preprocessor
/// saw it.
struct RecordedInclude {
    /// Header name as written without quotes or angle brackets (`vector`,
    /// `foo.h`).
    std::string spelled;

    /// Canonical path of the resolved header (CompilationUnit::file_path);
    /// empty when the lookup found no file.
    std::string resolved;

    /// Byte offset of `#` in the focus file's text (without BOM).
    std::uint32_t hash_offset = 0;

    /// 1-based line number of `#` in the focus file.
    std::uint32_t line = 0;

    bool angled = false;
};

/// One macro reference in the focus file's preamble, serialized for the
/// stateful worker parsing past the PCH.
struct RecordedMacroRef {
    std::string name;

    /// Canonical path of the file defining the macro; empty when defined in
    /// a built-in buffer (`<built-in>` / `<command line>`).
    std::string def_file;

    /// Byte offset of the definition name in `def_file` (without BOM).
    std::uint32_t def_offset = 0;

    /// Byte offset of the reference token in the focus file (without BOM).
    std::uint32_t ref_offset = 0;

    /// Explicit reference (`MacroExpands`, `MacroDefined` body,
    /// `MacroUndefined`); false for `Ambiguous` (`#ifdef`/`defined`).
    bool explicit_ref = true;
};

/// IWYU pragmas and non-self-contained headers observed while preprocessing
/// a compilation, stored by path rather than `UniqueID` so they survive
/// across worker processes, VFS views and cache reloads. Deduced associated
/// headers (`foo.cpp` -> `foo.h`) are intentionally excluded here so shared
/// preamble PCHs stay file-agnostic.
struct RecordedPragmas {
    /// `header canonical path -> verbatim public spelling` (empty string
    /// for `// IWYU pragma: private` without `, include ...`).
    std::vector<std::pair<std::string, std::string>> iwyu_public;

    /// `exported header canonical path -> exporter FileEntry::getName()`s.
    std::vector<std::pair<std::string, std::vector<std::string>>> iwyu_export_by;

    /// `standard header spelling (e.g. "<vector>") -> exporter names`.
    std::vector<std::pair<std::string, std::vector<std::string>>> std_iwyu_export_by;

    /// Canonical paths of headers that are not self-contained.
    std::vector<std::string> non_self_contained;

    /// Canonical paths of headers kept by `always_keep` or by focus-file
    /// `keep`/`begin_keep`/`associated`/`export` pragmas.
    std::vector<std::string> should_keep;

    bool empty() const {
        return iwyu_public.empty() && iwyu_export_by.empty() && std_iwyu_export_by.empty() &&
               non_self_contained.empty() && should_keep.empty();
    }
};

/// Include-cleaner state captured during a PCH build (`Preamble` or
/// `PrecompiledHeader`) and persisted in `.pch.idx`.
struct PreambleIncludeData {
    std::vector<RecordedInclude> includes;
    std::vector<RecordedMacroRef> macro_refs;
    RecordedPragmas pragmas;
    /// Open focus-file `begin_keep` / `begin_exports` block depths left at
    /// `preamble_bound` so the body parse keeps subsequent `#include`s until
    /// the matching `end_keep` / `end_exports`.
    std::uint32_t open_keep_blocks = 0;
    std::uint32_t open_export_blocks = 0;

    bool empty() const {
        return includes.empty() && macro_refs.empty() && pragmas.empty() && open_keep_blocks == 0 &&
               open_export_blocks == 0;
    }
};

/// Include-cleaner state captured during a `Content` parse past any loaded
/// PCH, kept in memory on the unit.
struct BodyIncludeData {
    std::vector<RecordedInclude> includes;
    std::vector<clang::include_cleaner::SymbolReference> macro_refs;
    RecordedPragmas pragmas;
    /// 1-based focus-file line numbers carrying a single-line `keep`,
    /// `associated` or `export` pragma (used to match trailing pragmas on
    /// the last `#include` of a preamble PCH).
    std::vector<std::uint32_t> keep_lines;
};

/// Inject serialized `pragmas` into `out`, resolving file paths to
/// `UniqueID` through `fm`. May be called repeatedly to layer base PCH,
/// preamble PCH and focus-file body pragmas.
void inject_pragmas(clang::include_cleaner::PragmaIncludes& out,
                    const RecordedPragmas& pragmas,
                    clang::FileManager& fm,
                    clang::tooling::stdlib::Lang lang);

/// Mark `id` as kept in `out` (used for the focus file's deduced associated
/// header).
void mark_keep(clang::include_cleaner::PragmaIncludes& out, llvm::sys::fs::UniqueID id);

class IncludeCleanerRecorder;

struct IncludeCleanerRecorderDeleter {
    void operator()(IncludeCleanerRecorder* recorder) const;
};

using IncludeCleanerRecorderPtr =
    std::unique_ptr<IncludeCleanerRecorder, IncludeCleanerRecorderDeleter>;

/// Attach a recorder to `pp` for `unit`. `record_focus_file` captures
/// focus-file includes and macro references (off for `PrecompiledHeader`,
/// which only contributes header pragmas); `live_macros` records live
/// `SymbolReference`s in `BodyIncludeData` instead of serializable
/// `RecordedMacroRef`s in `PreambleIncludeData`.
IncludeCleanerRecorderPtr attach_include_recorder(CompilationUnit& unit,
                                                  clang::Preprocessor& pp,
                                                  bool record_focus_file,
                                                  bool live_macros,
                                                  std::uint32_t initial_keep_blocks = 0,
                                                  std::uint32_t initial_export_blocks = 0);

/// Finalize the recorder after the parse finishes, transferring sorted
/// results onto `preamble_out` or `body_out`.
void finish_include_recorder(IncludeCleanerRecorder& recorder,
                             PreambleIncludeData& preamble_out,
                             BodyIncludeData& body_out);

}  // namespace clice
