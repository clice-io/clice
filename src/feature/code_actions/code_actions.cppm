module clice:feature.code_actions;

import :compile.compilation;
import :feature.counterparts;
import :feature.include_cleaner;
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
constexpr inline std::string_view declare = "refactor.rewrite.declare";
constexpr inline std::string_view implement_pure_virtuals =
    "refactor.rewrite.implementPureVirtuals";
constexpr inline std::string_view memberwise_constructor =
    "refactor.rewrite.generateMemberwiseConstructor";
constexpr inline std::string_view member_from_parameter = "refactor.rewrite.memberFromParameter";
constexpr inline std::string_view declare_special_members =
    "refactor.rewrite.declareSpecialMembers";
constexpr inline std::string_view populate_switch = "refactor.rewrite.populateSwitch";
constexpr inline std::string_view scopify_enum = "refactor.rewrite.scopifyEnum";
constexpr inline std::string_view expand_deduced_type = "refactor.rewrite.expandDeducedType";
constexpr inline std::string_view designated_initializers =
    "refactor.rewrite.designatedInitializers";
constexpr inline std::string_view argument_comments = "refactor.rewrite.argumentComments";
constexpr inline std::string_view reorder_definitions = "refactor.rewrite.reorderDefinitions";
constexpr inline std::string_view change_signature = "refactor.rewrite.changeSignature";
constexpr inline std::string_view remove_function = "refactor.rewrite.removeFunction";
constexpr inline std::string_view using_declarations = "refactor.rewrite.usingDeclarations";
constexpr inline std::string_view remove_using_namespace = "refactor.rewrite.removeUsingNamespace";
constexpr inline std::string_view add_using = "refactor.rewrite.addUsing";
constexpr inline std::string_view drop_qualifiers = "refactor.rewrite.dropQualifiers";
constexpr inline std::string_view extract_variable = "refactor.extract.variable";
constexpr inline std::string_view inline_variable = "refactor.inline.variable";
constexpr inline std::string_view extract_function = "refactor.extract.function";
constexpr inline std::string_view remove_braces = "refactor.rewrite.removeBraces";
constexpr inline std::string_view swap_if_branches = "refactor.rewrite.swapIfBranches";
constexpr inline std::string_view swap_operands = "refactor.rewrite.swapOperands";
constexpr inline std::string_view toggle_raw_string = "refactor.rewrite.toggleRawString";
constexpr inline std::string_view expand_macro = "refactor.inline.macro";
constexpr inline std::string_view expand_macro_one_level = "refactor.inline.macroOneLevel";

}  // namespace action_kind

/// The kinds the actions produce: the advertised capability, and what a
/// request's `only` filter is matched against.
constexpr inline std::array code_action_kinds = {
    protocol::CodeActionKind::QuickFix,
    protocol::CodeActionKind::SourceFixAll,
    action_kind::define_inline,
    action_kind::define_out_of_line,
    action_kind::define_missing,
    action_kind::declare,
    action_kind::implement_pure_virtuals,
    action_kind::memberwise_constructor,
    action_kind::member_from_parameter,
    action_kind::declare_special_members,
    action_kind::populate_switch,
    action_kind::scopify_enum,
    action_kind::expand_deduced_type,
    action_kind::designated_initializers,
    action_kind::argument_comments,
    action_kind::reorder_definitions,
    action_kind::change_signature,
    action_kind::remove_function,
    action_kind::using_declarations,
    action_kind::remove_using_namespace,
    action_kind::add_using,
    action_kind::drop_qualifiers,
    action_kind::extract_variable,
    action_kind::inline_variable,
    action_kind::extract_function,
    action_kind::remove_braces,
    action_kind::swap_if_branches,
    action_kind::swap_operands,
    action_kind::toggle_raw_string,
    action_kind::expand_macro,
    action_kind::expand_macro_one_level,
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
};

/// Edits of a file beside the focus file, at bytes of its text as the
/// compile read it, or as an InsertionRequest's placement did: they apply
/// while the file holds that text, `hash` its vfs::content_hash.
struct FileEdits {
    /// The file's identity (CompilationUnit::file_path).
    std::string path;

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

    /// The modules explicitly imported by the file, including those
    /// re-exported by them (`export import`).
    std::vector<std::string> imported;

    /// Whether the file already reaches `target` (`name` or `name:partition`):
    /// its own module unit, an explicitly imported primary module, or an
    /// imported partition of its own module.
    bool imports_reach(llvm::StringRef target) const {
        if(target.empty()) {
            return false;
        }
        if(target == module) {
            return true;
        }
        auto [primary, partition] = target.split(':');
        if(primary != llvm::StringRef(module).split(':').first) {
            return ranges::contains(imported, primary);
        }
        return !partition.empty() && ranges::contains(imported, target);
    }
};

/// The actions bringing `name` under `scope` ("std::" style, empty for an
/// unqualified name), which the focus file does not see: the import of each
/// module reaching it (index::ModuleReach), at `import_offset`, where the file takes
/// one; else the include of each header declaring it, at `insertion`.
struct UnresolvedNameRequest {
    std::string scope;
    std::string name;

    /// Whether the user opened the name with a global `::` qualifier
    /// (`::printf`, `::myns::Widget`), anchoring index lookup to the root
    /// scope.
    bool absolute = false;

    /// Whether `scope` was inferred from an unqualified standard name
    /// (`vector` → `"std::"`) rather than written in the source.
    bool inferred_scope = false;

    /// The header the standard library declares the name in, for one of its
    /// names: what an include brings, not a header the index finds.
    std::optional<std::string> standard_header;

    /// The standard library module reaching the name (`"std"` or `"std.compat"`),
    /// empty when only a header reaches it (C mode, standard macros, etc.).
    std::string standard_module;

    /// When set, skip toolchain headers found in the index for symbols whose
    /// scope matches this standard scope (`""` or `"std::"`): the standard
    /// library mapping already provided the portable header, while third-party
    /// libraries under driver search directories stay eligible.
    std::optional<std::string> skip_toolchain_scope;

    IncludeInsertion insertion;

    /// The focus file as an importer (action::importer_of).
    std::optional<Importer> importer;

    std::uint32_t import_offset = 0;
};

/// What an action changes that no file but the focus file may name, which
/// only the index tells: a name of one of `symbols` anywhere else, but
/// inside their own definitions, disables the action, saying where. With
/// `remove`, the declarations and definitions of the symbols in the other
/// files go with it.
struct UsesRequest {
    std::vector<std::uint64_t> symbols;

    /// What the symbols are to the user, as the reason names them ("'f'").
    std::string subject;

    bool remove = false;
};

/// A parameter's text, its name at `name` — for an unnamed one an empty
/// range where the name would go.
struct ParameterText {
    std::string text;
    LocalSourceRange name;
};

/// One parameter as the user wrote it into the edited declaration.
struct WrittenParameter {
    /// Where it stands in the focus file, its default argument included.
    LocalSourceRange range;

    /// As the declaration writes it, its default argument left out.
    ParameterText written;

    /// The default argument as written, empty for none.
    std::string default_argument;

    /// As the function's other declarations write it: as written where the
    /// edited declaration stands in the scope it declares the function in,
    /// else spelled for that scope.
    ParameterText declared;

    /// As the other functions of an override hierarchy write it, spelled
    /// from file scope; nullopt where only the function's scope names its
    /// type.
    std::optional<ParameterText> anywhere;
};

/// The parameters the user wrote into a declaration of the focus file,
/// which its function's other declarations and calls take on once the
/// index finds the function as the file was before.
struct SignatureRequest {
    std::string function;

    /// Where the declaration spells the function's name.
    std::uint32_t name = 0;

    /// The text between the parentheses of its parameter list.
    LocalSourceRange list;

    std::vector<WrittenParameter> parameters;
};

/// What the project decides, by its index and its modules: resolve_actions
/// resolves it.
using IndexRequest = std::
    variant<DefineRequest, InsertionRequest, UnresolvedNameRequest, UsesRequest, SignatureRequest>;

struct CodeAction {
    std::string title;
    protocol::CodeActionKind kind;

    /// The edits of the focus file, made whatever the index request
    /// adds.
    std::vector<TextReplacement> edits;

    /// The edits of the other files the compile read.
    std::vector<FileEdits> files;

    /// Why the action cannot be applied, which leaves it without edits.
    std::optional<std::string> disabled;

    std::optional<IndexRequest> index;
};

/// The code actions available on a selection of the focus file, and the
/// one applying every fix of the file, computed where `only` admits it
/// (admits): a request for it alone gets nothing else. Every action is
/// computed to completion against this AST: single-TU actions carry their
/// edits, the ones needing the project carry their request.
auto code_actions(CompilationUnit& unit,
                  LocalSourceRange selection,
                  llvm::ArrayRef<protocol::CodeActionKind> only,
                  const IncludeCleanerResults* include_cleaner = nullptr)
    -> std::vector<CodeAction>;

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

    /// The index reading the focus file as closed, from the shard of its
    /// text before the edit, which a change of signature is measured
    /// against; null changes no signature.
    const index::IndexQuery* before_edit = nullptr;

    /// The project's files, and where a change of signature may edit
    /// (SignatureInputs); read with before_edit alone.
    FileTable* files = nullptr;

    const RenameScope* scope = nullptr;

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

    /// Whether a toolchain-discovered standard library module (`std` or
    /// `std.compat`) is available to the focus file.
    llvm::function_ref<bool(llvm::StringRef module)> has_std_module;

    /// The argument an `#include` bringing `header` takes in the focus file
    /// (IncludeArguments); nullopt when none does.
    llvm::function_ref<std::optional<std::string>(Fid header, bool exclude_toolchain)>
        include_argument;

    /// Whether some unit of the build has no index record yet: what only it
    /// names, the index does not know.
    bool units_pending = false;

    /// A file's text now, its open buffer's, else the disk's; null when it
    /// cannot be read. Read only for the files an InsertionRequest's text
    /// goes to, and for those a UsesRequest's symbols may be named in whose
    /// index moved on.
    llvm::function_ref<SourceText*(Fid file)> text_of;
};

/// A code action with its index request resolved: it edits the focus file
/// and other files, or holds text no file takes.
struct ResolvedAction {
    std::string title;
    protocol::CodeActionKind kind;

    /// The edits of the focus file, at bytes of its text.
    std::vector<TextReplacement> edits;

    /// The edits of other files: those the compile read, those an
    /// InsertionRequest places, and those a UsesRequest's index removes
    /// from.
    std::vector<FileEdits> files;

    /// The texts of an InsertionRequest the index keeps, when no file of
    /// its destination is known: a run without a project.
    std::vector<std::string> unplaced;

    std::optional<std::string> disabled;

    /// What the action leaves alone, which the user is told once it is
    /// made.
    std::string notice;
};

/// The command telling the user an action's notice (ResolvedAction::
/// notice), which a client runs once it applied the action's edits.
constexpr inline std::string_view show_notice_command = "clice.lsp.showNotice";

/// The actions `only` admits, their index requests resolved. A
/// definition another source defines already is dropped, an action whose
/// definitions all are goes; an InsertionRequest becomes one action per
/// file of its destination, at most three: after the definitions of its
/// container's members there, else at the end of a block of its namespace,
/// else at the end; an UnresolvedNameRequest becomes one action per module
/// or header reaching the name; a UsesRequest disables its action where
/// another file names its symbols, or where the index may not know all
/// that does.
auto resolve_actions(std::vector<CodeAction> actions,
                     llvm::ArrayRef<protocol::CodeActionKind> only,
                     const ResolveInputs& inputs) -> std::vector<ResolvedAction>;

/// A file an action edits beside the focus file, as it is now: the
/// document an edit names and its text.
struct EditedFile {
    protocol::OptionalVersionedTextDocumentIdentifier document;
    SourceText* text;
};

/// The LSP form of resolved actions: the focus file's edits placed in the
/// text `positions` maps, each file's edit naming it as `focus`, another
/// file's as `edited` finds it by its identity. An action holding text no
/// file takes is left out, and so is one editing a file `edited` does not
/// find, or finds holding other text than the edits were made for. One
/// with a notice runs show_notice_command once applied.
auto to_protocol(std::vector<ResolvedAction> actions,
                 const PositionMap& positions,
                 PositionEncoding encoding,
                 const protocol::OptionalVersionedTextDocumentIdentifier& focus,
                 llvm::function_ref<std::optional<EditedFile>(llvm::StringRef path)> edited)
    -> std::vector<protocol::CodeAction>;

}  // namespace clice::feature
