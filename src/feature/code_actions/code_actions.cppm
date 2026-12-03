module clice:feature.code_actions;

import :compile.compilation;
import :feature.code_actions.change_signature;
import :feature.rename;
import :index.query;
import :index.query.site;
import :support.prelude;
import :syntax.dependency_graph;
import :syntax.source_text;
import :syntax.token;
import :vfs.file_table;
import :vfs.ids;
import :vfs.path;

namespace clice::feature {

/// One kind per refactoring, below the standard `refactor.rewrite`,
/// `refactor.extract` and `refactor.inline`, so that a client can ask for
/// one alone: an editor binds a key to it. Fixes are all `quickfix`, but
/// the one applying every fix of the file, `source.fixAll`, which an editor
/// runs on save.
namespace action_kind {

constexpr inline std::string_view define_inline = "refactor.rewrite.define.inline";
constexpr inline std::string_view define_out_of_line = "refactor.rewrite.define.outOfLine";
constexpr inline std::string_view define_missing = "refactor.rewrite.define.missing";
constexpr inline std::string_view implement_pure_virtuals =
    "refactor.rewrite.implementPureVirtuals";
constexpr inline std::string_view memberwise_constructor =
    "refactor.rewrite.generateMemberwiseConstructor";
constexpr inline std::string_view declare_special_members =
    "refactor.rewrite.declareSpecialMembers";
constexpr inline std::string_view populate_switch = "refactor.rewrite.populateSwitch";
constexpr inline std::string_view expand_deduced_type = "refactor.rewrite.expandDeducedType";
constexpr inline std::string_view reorder_definitions = "refactor.rewrite.reorderDefinitions";
constexpr inline std::string_view change_signature = "refactor.rewrite.changeSignature";
constexpr inline std::string_view extract_variable = "refactor.extract.variable";
constexpr inline std::string_view extract_function = "refactor.extract.function";
constexpr inline std::string_view inline_variable = "refactor.inline.variable";
constexpr inline std::string_view remove_braces = "refactor.rewrite.removeBraces";
constexpr inline std::string_view swap_if_branches = "refactor.rewrite.swapIfBranches";
constexpr inline std::string_view toggle_raw_string = "refactor.rewrite.toggleRawString";
constexpr inline std::string_view expand_macro = "refactor.inline.macro";
constexpr inline std::string_view expand_macro_one_level = "refactor.inline.macroOneLevel";

}  // namespace action_kind

/// The kinds the actions produce: the advertised capability, and what a
/// request's `only` filter is matched against.
constexpr inline std::array code_action_kinds = {
    protocol::CodeActionKind::QuickFix,  protocol::CodeActionKind::SourceFixAll,
    action_kind::define_inline,          action_kind::define_out_of_line,
    action_kind::define_missing,         action_kind::implement_pure_virtuals,
    action_kind::memberwise_constructor, action_kind::declare_special_members,
    action_kind::populate_switch,        action_kind::expand_deduced_type,
    action_kind::reorder_definitions,    action_kind::change_signature,
    action_kind::extract_variable,       action_kind::extract_function,
    action_kind::inline_variable,        action_kind::remove_braces,
    action_kind::swap_if_branches,       action_kind::toggle_raw_string,
    action_kind::expand_macro,           action_kind::expand_macro_one_level,
};

/// One definition the index vets: dropped when any source knows a
/// definition of its symbol — this TU proved nothing defines it here,
/// another TU may.
struct DefinitionPiece {
    std::uint64_t entity = 0;
    std::string text;
};

/// Definitions to insert into the focus file once the index vetted them:
/// the surviving pieces joined by blank lines replace `range`, wrapped in
/// `before` and `after`, formatted by whoever assembles them.
struct DefineRequest {
    LocalSourceRange range;
    std::string before;
    std::string after;
    std::vector<DefinitionPiece> pieces;
};

/// Definitions to insert into the file's host source once the index
/// vetted them: after the definitions of `container`'s members there, at
/// its end when it has none (a container of 0 goes to the end outright).
/// The texts are fully qualified, valid at namespace scope anywhere in
/// the host.
struct DefineInHostRequest {
    std::uint64_t container = 0;
    std::vector<DefinitionPiece> pieces;
};

/// Where a new `#include` line goes in the focus file. A module unit
/// without a global module fragment gets one opened there.
struct IncludeInsertion {
    std::uint32_t offset = 0;
    bool opens_fragment = false;

    /// The text inserting `#include <header>`, the header spelled with its
    /// quotes or brackets.
    std::string text(llvm::StringRef header) const {
        return std::format("{}#include {}\n", opens_fragment ? "module;\n" : "", header);
    }
};

/// The file a name is reached from, as its compile sees it.
struct Importer {
    /// It is a unit of a named module or imports one.
    bool uses_modules = false;

    /// The module it is a unit of, `name` or `name:partition`; empty
    /// outside a named module.
    std::string module;
};

/// The actions bringing `name` under `scope` ("std::" style, empty for an
/// unqualified name), which the focus file does not see: the import of each
/// module reaching it (index::ModuleReach), at `import_offset`, where the file takes
/// one; else the include of each header declaring it, at `insertion`.
struct UnresolvedNameRequest {
    std::string scope;
    std::string name;

    /// The header the standard library declares the name in, for one of its
    /// names: what an include brings, not a header the index finds.
    std::optional<std::string> standard_header;

    IncludeInsertion insertion;

    /// The focus file as an importer (action::importer_of).
    std::optional<Importer> importer;

    std::uint32_t import_offset = 0;
};

/// What the project decides, by its index and its modules: resolve_actions
/// resolves it.
using IndexRequest =
    std::variant<DefineRequest, DefineInHostRequest, UnresolvedNameRequest, SignatureRequest>;

struct CodeAction {
    std::string title;
    protocol::CodeActionKind kind;
    std::vector<TextReplacement> edits;
    std::optional<IndexRequest> index;
};

/// The code actions available on a selection of the focus file, and the
/// one applying every fix of the file, computed where `only` admits it
/// (admits): a request for it alone gets nothing else. Every action is
/// computed to completion against this AST: single-TU actions carry their
/// edits, the ones needing the project carry their request.
auto code_actions(CompilationUnit& unit,
                  LocalSourceRange selection,
                  llvm::ArrayRef<protocol::CodeActionKind> only) -> std::vector<CodeAction>;

/// Whether a request's kind filter (LSP CodeActionContext.only) admits
/// `kind`: LSP kinds are hierarchical, a requested "refactor" admits
/// "refactor.rewrite"; an empty filter admits every kind.
bool admits(llvm::ArrayRef<protocol::CodeActionKind> only, llvm::StringRef kind);

/// Whether `only` admits any kind of code_action_kinds: when it admits
/// none, there is nothing to compute.
bool admits_any(llvm::ArrayRef<protocol::CodeActionKind> only);

/// What the index requests of code actions are resolved against: the
/// project's index and modules, the focus file, and the host source a
/// header's definitions go to.
struct ResolveInputs {
    /// Null resolves as an empty index would: every definition is kept and
    /// no header declares a name.
    const index::IndexQuery* query = nullptr;

    /// The index reading the focus file as closed, from the shard of its
    /// text before the edit, which a change of signature is measured
    /// against; null changes no signature.
    const index::IndexQuery* before_edit = nullptr;

    /// The project's files, and where a change of signature may edit
    /// (SignatureInputs); read with before_edit alone.
    FileTable* files = nullptr;

    const RenameScope* scope = nullptr;

    llvm::function_ref<bool()> units_pending;

    /// The project's modules; null resolves as a project building none.
    const DependencyGraph* graph = nullptr;

    /// The focus file, the path whose clang-format style formats the
    /// definitions placed in it, and its text.
    Fid file;
    llvm::StringRef path;
    llvm::StringRef content;

    /// The host source; invalid when the file has none.
    Fid host;

    /// The host's path as the user knows it, which names it in the
    /// action's title.
    llvm::StringRef host_path;

    /// The path whose clang-format style formats the definitions placed
    /// in the host.
    llvm::StringRef host_style_path;

    /// The host's text, read only when the index places nothing there.
    llvm::function_ref<SourceText*()> host_text;

    /// The argument an `#include` bringing `header` takes in the focus file
    /// (IncludeArguments); nullopt when none does.
    llvm::function_ref<std::optional<std::string>(Fid header)> include_argument;
};

/// Definitions inserted into the host source at `at`, a point of its text.
struct HostInsertion {
    index::LineColumn at;
    std::string text;
};

/// A code action with its index request resolved: it edits the focus
/// file, inserts into the host, or holds definitions no host takes.
struct ResolvedAction {
    std::string title;
    protocol::CodeActionKind kind;

    /// The edits of the focus file, at bytes of its text.
    std::vector<TextReplacement> edits;

    std::optional<HostInsertion> host;

    /// The definitions of a DefineInHostRequest the index keeps, when the
    /// file has no host to place them in.
    std::vector<std::string> host_definitions;

    /// The edits of the project's other files: a change of signature's.
    std::vector<SignatureEdit> elsewhere;

    /// Why the action cannot be made, which a client may show it with.
    std::string refusal;

    /// What the action leaves alone, which the user is told once it is
    /// made.
    std::string notice;
};

/// The command telling the user an action's notice (ResolvedAction::
/// notice), which a client runs once it applied the action's edits.
constexpr inline std::string_view show_notice_command = "clice.lsp.showNotice";

/// The actions `only` admits, their index requests resolved. A
/// definition another source defines already is dropped, an action whose
/// definitions all are goes; definitions for the host go after the
/// definitions of their container's members there, else at its end; an
/// UnresolvedNameRequest becomes one action per module or header reaching
/// the name.
auto resolve_actions(std::vector<CodeAction> actions,
                     llvm::ArrayRef<protocol::CodeActionKind> only,
                     const ResolveInputs& inputs) -> std::vector<ResolvedAction>;

/// How resolved actions take their LSP form.
struct ActionForm {
    /// The text the focus file's edits are placed in.
    PositionMap positions;

    PositionEncoding encoding;

    /// The focus file and the host as each file's edit names them.
    protocol::OptionalVersionedTextDocumentIdentifier focus;

    protocol::OptionalVersionedTextDocumentIdentifier host;

    /// The version of another file's open buffer; none for a closed file.
    llvm::function_ref<std::optional<int>(Fid)> version_of;

    /// An action that cannot be made is shown disabled, with its refusal;
    /// without, it is left out.
    bool disabled = false;
};

/// The LSP form of resolved actions. An action holding definitions no
/// host takes is left out; one with a notice runs show_notice_command
/// once applied.
auto to_protocol(std::vector<ResolvedAction> actions, const ActionForm& form)
    -> std::vector<protocol::CodeAction>;

}  // namespace clice::feature
