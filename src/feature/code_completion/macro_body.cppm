/// Code completion inside `#define` macro replacement lists: parameter
/// completion after `#`, invocation detection for native expansion-point
/// completion, and synthetic buffer rewriting when no invocation exists.

module clice:feature.code_completion.macro_body;

import :compile.compilation;
import :feature.code_completion.cursor;
import :feature.code_completion;
import :support.prelude;
import :syntax.position;
import :syntax.token;

namespace clice::feature {

/// A contiguous span copied verbatim from the original macro body into the
/// synthesized buffer, used to map Clang FixIt ranges back to original
/// offsets.
struct SyntheticRun {
    std::uint32_t synthetic_begin = 0;
    std::uint32_t original_begin = 0;
    std::uint32_t length = 0;
};

/// A `#define` replacement list rewritten into valid C/C++ syntax starting at
/// `MacroBody::directive_begin`, leaving `[0, directive_begin)` byte-identical
/// so the partial-preamble PCH stays valid.
struct SynthesizedMacro {
    /// Complete replacement bytes for the focus file (BOM preserved).
    std::string bytes;

    /// Completion offset in the synthesized text (BOM excluded).
    std::uint32_t offset = 0;

    /// Offset range of the synthetic wrapper prologue (wrapper function name,
    /// template parameters, parameter list) in the synthesized text.
    LocalSourceRange prologue;

    /// Byte-level copy runs from `[body_begin, cursor_offset)`.
    std::vector<SyntheticRun> runs;

    /// Original `directive_begin` (BOM excluded): offsets before it are
    /// identical in both buffers.
    std::uint32_t directive_begin = 0;

    /// Whether the macro's parameters were declared in the synthetic AST
    /// (false for top-level namespace/function wrappers).
    bool params_in_ast = false;

    /// Map a byte range in the synthesized text back to the original focus
    /// text; nullopt if it falls on synthetic-only text.
    std::optional<LocalSourceRange> map_range(LocalSourceRange range) const;

    /// Whether `decl` is an internal synthetic placeholder (`__clice_macro`,
    /// `__clice_T0`, ...) that must stay hidden from completion candidates.
    bool is_internal_decl(const clang::NamedDecl* decl, CompilationUnit& unit) const;

    /// Whether `decl` is a synthesized macro parameter whose placeholder type
    /// must not be shown to the user.
    bool is_macro_param(const clang::NamedDecl* decl, CompilationUnit& unit) const;
};

/// Whether the text after `macro` (including any header-context suffix) names
/// `macro.name` before an `#undef` or redefinition, so Clang's native
/// macro-expansion completion may fire at a real call site.
bool macro_invoked_after(llvm::StringRef text,
                         const MacroBody& macro,
                         const CompilationInput& input,
                         const clang::LangOptions& dialect);

/// Build a synthesized buffer replacing `macro` at `macro.directive_begin` so
/// Clang can parse and complete its replacement list up to `offset`. Returns
/// nullopt in enclosing scopes that cannot hold a wrapper (such as an enum).
std::optional<SynthesizedMacro> synthesize_macro_body(const CompilationInput& input,
                                                      llvm::StringRef raw_bytes,
                                                      std::uint32_t offset,
                                                      const MacroBody& macro,
                                                      const clang::LangOptions& dialect);

/// Direct completion for the macro's own parameters (used after `#`
/// stringification in a function-like macro).
protocol::CompletionList macro_param_completion(const MacroBody& macro,
                                                llvm::StringRef text,
                                                std::uint32_t offset,
                                                const PositionMap& map,
                                                PositionEncoding encoding,
                                                const CodeCompletionOptions& options,
                                                const CompletionClient& client);

}  // namespace clice::feature
