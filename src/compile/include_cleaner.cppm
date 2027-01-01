/// Preprocessor and pragma recording for include-cleaner analysis, and its
/// serializable preamble representation carried across worker processes.

module clice:compile.include_cleaner;

import :support.prelude;

namespace clice {

class CompilationUnit;

}

namespace clice::include_cleaner {

/// One `#include` directive written in the focus file, as the preprocessor
/// saw it.
struct Include {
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
struct MacroRef {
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
struct Pragmas {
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

/// Open focus-file `begin_keep` / `begin_exports` block depths carried across
/// `preamble_bound` so the body parse keeps subsequent `#include`s until the
/// matching `end_keep` / `end_exports`.
struct OpenBlocks {
    std::uint32_t keep = 0;
    std::uint32_t exports = 0;
};

/// Live include-cleaner state captured during a compile, alive for the
/// unit's lifetime.
struct Record {
    std::vector<Include> includes;
    std::vector<clang::include_cleaner::SymbolReference> macro_refs;
    Pragmas pragmas;
    OpenBlocks open_blocks;
    /// 1-based focus-file line numbers carrying a single-line `keep`,
    /// `associated` or `export` pragma (used to match trailing pragmas on
    /// the last `#include` of a preamble PCH).
    std::vector<std::uint32_t> keep_lines;
};

/// Portable include-cleaner snapshot persisted in `.pch.idx` and reused
/// across worker processes.
struct PreambleRecord {
    std::vector<Include> includes;
    std::vector<MacroRef> macro_refs;
    Pragmas pragmas;
    OpenBlocks open_blocks;
};

class Recorder;

struct RecorderDeleter {
    void operator()(Recorder* recorder) const;
};

using RecorderPtr = std::unique_ptr<Recorder, RecorderDeleter>;

/// Attach a recorder to `pp` for `unit`. When `focus_file` is false
/// (`PrecompiledHeader`), only header-level IWYU pragmas are recorded.
RecorderPtr attach_recorder(CompilationUnit& unit,
                            clang::Preprocessor& pp,
                            bool focus_file,
                            OpenBlocks open_blocks = {});

/// Detach and finalize `recorder` after the parse ends.
std::unique_ptr<Record> finish(Recorder& recorder);

/// Convert a live `Record` into a portable `PreambleRecord` while `unit`
/// is still alive.
PreambleRecord snapshot(CompilationUnit& unit, const Record& record);

}  // namespace clice::include_cleaner
