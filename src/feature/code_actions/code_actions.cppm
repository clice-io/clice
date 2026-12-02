module clice:feature.code_actions;

import :compile.compilation;
import :feature.counterparts;
import :index.query;
import :index.query.site;
import :support.prelude;
import :syntax.dependency_graph;
import :syntax.source_text;
import :syntax.token;
import :vfs.ids;
import :vfs.path;

namespace clice::feature {

/// One kind per refactoring, below the standard `refactor.rewrite` and
/// `refactor.inline`, so that a client can ask for one alone: an editor
/// binds a key to it. Fixes are all `quickfix`.
namespace action_kind {

constexpr inline std::string_view define_inline = "refactor.rewrite.define.inline";
constexpr inline std::string_view define_out_of_line = "refactor.rewrite.define.outOfLine";
constexpr inline std::string_view define_missing = "refactor.rewrite.define.missing";
constexpr inline std::string_view declare = "refactor.rewrite.declare";
constexpr inline std::string_view implement_pure_virtuals =
    "refactor.rewrite.implementPureVirtuals";
constexpr inline std::string_view memberwise_constructor =
    "refactor.rewrite.generateMemberwiseConstructor";
constexpr inline std::string_view declare_special_members =
    "refactor.rewrite.declareSpecialMembers";
constexpr inline std::string_view populate_switch = "refactor.rewrite.populateSwitch";
constexpr inline std::string_view expand_deduced_type = "refactor.rewrite.expandDeducedType";
constexpr inline std::string_view reorder_definitions = "refactor.rewrite.reorderDefinitions";
constexpr inline std::string_view expand_macro = "refactor.inline.macro";

}  // namespace action_kind

/// The kinds the actions produce: the advertised capability, and what a
/// request's `only` filter is matched against.
constexpr inline std::array code_action_kinds = {
    protocol::CodeActionKind::QuickFix,
    action_kind::define_inline,
    action_kind::define_out_of_line,
    action_kind::define_missing,
    action_kind::declare,
    action_kind::implement_pure_virtuals,
    action_kind::memberwise_constructor,
    action_kind::declare_special_members,
    action_kind::populate_switch,
    action_kind::expand_deduced_type,
    action_kind::reorder_definitions,
    action_kind::expand_macro,
};

/// A definition or a declaration an action inserts. One with an entity
/// is dropped when any source knows a definition of it: this TU proved
/// nothing defines it here, another TU may. Text moved from the focus file
/// has none.
struct DefinitionPiece {
    std::uint64_t entity = 0;

    /// The text at file scope, valid anywhere there.
    std::string text;

    /// The text inside a block of the namespace its request's `scope`
    /// names; empty when the request has no scope.
    std::string scoped;
};

/// Definitions to insert into the focus file once the index vetted them:
/// the surviving pieces joined by blank lines replace `range`, wrapped in
/// `before` and `after`, formatted by whoever assembles them.
struct DefineRequest {
    LocalSourceRange range;
    std::string before;
    std::string after;
    std::vector<DefinitionPiece> pieces;

    /// The module whose private module fragment `before` opens, which only
    /// its sole unit may have ([module.private.frag]): the action goes when
    /// the project knows another unit of it. Empty when it opens none.
    std::string opens_fragment_of;
};

/// A name a text finds at namespace scope, with every entity of that name
/// the namespaces it is found in declare in the compile: a file declaring
/// another one may make lookup find it.
struct UsedName {
    std::string name;
    std::vector<std::uint64_t> entities;
};

/// An offset in a file of the project, the file by identity, as
/// CompilationUnit::file_path names it.
struct PathOffset {
    std::string path;
    std::uint32_t offset = 0;
};

/// The files of the project an InsertionRequest's text goes to, which
/// resolve_actions picks.
enum class Destination : std::uint8_t {
    /// The focus file's host source.
    Host,
    /// The implementation units of the focus file's module, `module M;`.
    ImplementationUnits,
    /// The interface units of the focus file's module, its partitions'
    /// included. The text is a declaration, which goes there exported.
    InterfaceUnits,
};

/// Text to insert into other files of the project once the index vetted
/// it, one action per file the destination names: after the definitions
/// of `container`'s members there; else at the end of the last block there
/// of the namespace `scope` names, as the pieces' `scoped` text; else at
/// the end of the file, or of an interface unit's purview, as their file
/// scope text.
struct InsertionRequest {
    Destination destination = Destination::Host;

    /// The text moves there from the focus file: its titles say it goes
    /// "to" each file rather than "in" it.
    bool moves = false;

    /// The module the focus file is a unit of, `M` of `M:part`, whose
    /// units a module's destination names.
    std::string module;

    /// 0 for no container.
    std::uint64_t container = 0;

    /// The names of the namespaces enclosing the pieces' entities,
    /// outermost first; empty in the global namespace, or one an inline or
    /// unnamed namespace encloses.
    std::vector<std::string> scope;

    std::vector<DefinitionPiece> pieces;

    /// The files declaring what the text names, or defining the macros it
    /// expands, that a file the text goes to must read: a header it must
    /// include, a module unit it must be or import. By identity, as
    /// CompilationUnit::file_path names them.
    std::vector<std::string> reads;

    /// The names the text finds at namespace scope: a file declaring
    /// another entity of one of them there takes no text.
    std::vector<UsedName> names;

    /// Where the first declaration of a name the text uses ends in a file
    /// it may go to, the last of them in each: the text goes past it there.
    std::vector<PathOffset> after;

    /// The classes the text needs complete: in a file it goes to, it goes
    /// past their definitions there, as its index knows.
    std::vector<std::uint64_t> complete;

    /// Those of them its compile defines nowhere: a file it goes to
    /// defines each.
    std::vector<std::uint64_t> defines;
};

/// Edits of a file the focus file's compile read other than the focus
/// file, a header it includes, at bytes of the text the compile read.
struct FileEdits {
    /// The file's identity, as CompilationUnit::file_path names it.
    std::string path;

    /// The hash of the text the edits are at (vfs::content_hash): another
    /// text there now drops the action.
    std::uint64_t hash = 0;

    std::vector<TextReplacement> edits;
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
using IndexRequest = std::variant<DefineRequest, InsertionRequest, UnresolvedNameRequest>;

struct CodeAction {
    std::string title;
    protocol::CodeActionKind kind;

    /// The edits of the focus file, made whatever the index request
    /// adds.
    std::vector<TextReplacement> edits;

    /// The edits of the other files the compile read.
    std::vector<FileEdits> elsewhere;

    std::optional<IndexRequest> index;
};

/// The code actions available on a selection of the focus file. Every
/// action is computed to completion against this AST: single-TU actions
/// carry their edits, the ones needing the project carry their request.
auto code_actions(CompilationUnit& unit, LocalSourceRange selection) -> std::vector<CodeAction>;

/// Whether a request's kind filter (LSP CodeActionContext.only) admits
/// `kind`: LSP kinds are hierarchical, a requested "refactor" admits
/// "refactor.rewrite"; an empty filter admits every kind.
bool admits(llvm::ArrayRef<protocol::CodeActionKind> only, llvm::StringRef kind);

/// Whether `only` admits any kind of code_action_kinds: when it admits
/// none, there is nothing to compute.
bool admits_any(llvm::ArrayRef<protocol::CodeActionKind> only);

/// How a file of the project other than the focus file shows and formats.
struct OtherFile {
    /// The path the user knows it by, which names it in titles.
    std::string shown;

    /// The path whose clang-format style formats what is placed in it.
    std::string style_path;
};

/// What the index requests of code actions are resolved against: the
/// project's index and modules, the focus file, and the other files their
/// edits go to.
struct ResolveInputs {
    /// Null resolves as an empty index would: every definition is kept, no
    /// header declares a name, and no other file of the project is known.
    const index::IndexQuery* query = nullptr;

    /// The project's modules; null resolves as a project building none.
    const DependencyGraph* graph = nullptr;

    /// The focus file, the path whose clang-format style formats the
    /// definitions placed in it, and its text.
    Fid file;
    llvm::StringRef path;
    llvm::StringRef content;

    /// The host source; invalid when the file has none.
    Fid host;

    /// The units of a module but the focus file, best first (module_units);
    /// null in a run without a project.
    llvm::function_ref<std::vector<ModuleUnit>(llvm::StringRef module)> module_units;

    /// A file other than the focus file an action edits, by its identity.
    llvm::function_ref<OtherFile(llvm::StringRef path)> other;

    /// Its text now, read only when the index places nothing there or an
    /// edit is at a place of it; null when it cannot be read.
    llvm::function_ref<SourceText*(llvm::StringRef path)> text;

    /// The argument an `#include` bringing `header` takes in the focus file
    /// (IncludeArguments); nullopt when none does.
    llvm::function_ref<std::optional<std::string>(Fid header)> include_argument;
};

/// An edit of a file other than the focus file, at places of its text now.
struct PlacedEdit {
    index::LineColumn begin;
    index::LineColumn end;
    std::string text;
};

/// The edits of a file other than the focus file.
struct FileChange {
    /// The file's identity.
    std::string path;

    std::vector<PlacedEdit> edits;
};

/// A code action with its index request resolved: it edits the focus file
/// and other files, or holds text no file takes.
struct ResolvedAction {
    std::string title;
    protocol::CodeActionKind kind;

    /// The edits of the focus file, at bytes of its text.
    std::vector<TextReplacement> edits;

    std::vector<FileChange> changes;

    /// The texts of an InsertionRequest the index keeps, when no file of
    /// its destination is known: a run without a project.
    std::vector<std::string> unplaced;
};

/// The actions `only` admits, their index requests resolved. A
/// definition another source defines already is dropped, an action whose
/// definitions all are goes; an InsertionRequest becomes one action per
/// file of its destination, at most three, that reads what its text needs:
/// after the definitions of its container's members there, else at the end
/// of a block of its namespace, else at the end; an UnresolvedNameRequest
/// becomes one action per module or header reaching the name. An action
/// editing another file whose text is not the one its compile read goes.
auto resolve_actions(std::vector<CodeAction> actions,
                     llvm::ArrayRef<protocol::CodeActionKind> only,
                     const ResolveInputs& inputs) -> std::vector<ResolvedAction>;

/// The LSP form of resolved actions: the focus file's edits placed in the
/// text `positions` maps, each file's edit naming it as `focus` or
/// `document`, by its identity, does. An action holding text no file
/// takes is left out.
auto to_protocol(
    std::vector<ResolvedAction> actions,
    const PositionMap& positions,
    PositionEncoding encoding,
    const protocol::OptionalVersionedTextDocumentIdentifier& focus,
    llvm::function_ref<protocol::OptionalVersionedTextDocumentIdentifier(llvm::StringRef path)>
        document) -> std::vector<protocol::CodeAction>;

}  // namespace clice::feature
