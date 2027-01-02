/// The inside of the code action layer: what an action reads, how the
/// table anchors it, and the floor every action stands on. An action is a
/// function from a selection to CodeAction values, computed to completion
/// against one AST; the table in table.cpp decides which actions a
/// selection is offered. Nothing here asks the index or knows the protocol.

module clice:feature.code_actions.action;

import :compile.compilation;
import :feature.code_actions;
import :feature.include_cleaner;
import :index.query.reach;
import :semantic.selection;
import :semantic.semantics;
import :support.prelude;
import :syntax.lexical_scan;

namespace clice::feature::action {

struct Context {
    CompilationUnit& unit;
    /// The node the action anchored on.
    const SelectionTree::Node& node;
    /// The innermost node the selection covers, `node` or one below it.
    const SelectionTree::Node& innermost;
    /// The range the request selects, empty at a cursor: what code moves,
    /// where the node does not tell.
    LocalSourceRange selection;
    /// Whether the focus file is a header: a definition then belongs in the
    /// host source (Destination::Host) as much as in the header.
    bool focus_is_header;
};

using Run = void (*)(const Context& ctx, std::vector<CodeAction>& out);

enum class Reach : std::uint8_t {
    /// The node itself must be the innermost node the selection covers.
    Innermost,
    /// Any node from the innermost covered one up to the root.
    Ancestors,
};

struct Spec {
    clang::ASTNodeKind anchor;
    Reach reach;
    Run run;
    /// Reformat the edits with the file's clang-format style.
    bool format;
};

void define(const Context& ctx, std::vector<CodeAction>& out);
void define_missing(const Context& ctx, std::vector<CodeAction>& out);
void declare(const Context& ctx, std::vector<CodeAction>& out);
void implement_pure_virtuals(const Context& ctx, std::vector<CodeAction>& out);
void memberwise_constructor(const Context& ctx, std::vector<CodeAction>& out);
void member_from_parameter(const Context& ctx, std::vector<CodeAction>& out);
void special_members(const Context& ctx, std::vector<CodeAction>& out);
void populate_switch(const Context& ctx, std::vector<CodeAction>& out);
void scopify_enum(const Context& ctx, std::vector<CodeAction>& out);
void expand_deduced_type(const Context& ctx, std::vector<CodeAction>& out);
void designated_initializers(const Context& ctx, std::vector<CodeAction>& out);
void argument_comments(const Context& ctx, std::vector<CodeAction>& out);
void reorder_definitions(const Context& ctx, std::vector<CodeAction>& out);
void change_signature(const Context& ctx, std::vector<CodeAction>& out);
void remove_function(const Context& ctx, std::vector<CodeAction>& out);
void using_directive(const Context& ctx, std::vector<CodeAction>& out);
void add_using(const Context& ctx, std::vector<CodeAction>& out);
void drop_qualifiers(const Context& ctx, std::vector<CodeAction>& out);
void extract_variable(const Context& ctx, std::vector<CodeAction>& out);
void inline_variable(const Context& ctx, std::vector<CodeAction>& out);
void extract_function(const Context& ctx, std::vector<CodeAction>& out);
void remove_braces(const Context& ctx, std::vector<CodeAction>& out);
void swap_if_branches(const Context& ctx, std::vector<CodeAction>& out);
void swap_operands(const Context& ctx, std::vector<CodeAction>& out);
void toggle_raw_string(const Context& ctx, std::vector<CodeAction>& out);

/// Anchored on the macro expansion under the selection, not on the tree.
void expand_macro(CompilationUnit& unit, LocalSourceRange selection, std::vector<CodeAction>& out);

/// Anchored on an unresolved name the compiler diagnosed at the selection.
void add_include(CompilationUnit& unit, LocalSourceRange selection, std::vector<CodeAction>& out);

/// Quick fixes for unused and missing includes overlapping the selection.
void include_cleaner_fixes(const IncludeCleanerResults& results,
                           LocalSourceRange selection,
                           std::vector<CodeAction>& out);

/// The fixes the diagnostics on the selection carry, the compiler's and
/// clang-tidy's: each diagnostic's own and those of its notes.
/// Beside each, every fix of its kind in the file at once, where the file
/// has another.
void fix_its(CompilationUnit& unit, LocalSourceRange selection, std::vector<CodeAction>& out);

/// Every fix the focus file's warnings carry of their own, at once: no
/// error's, no note's, which is an alternative, and of fixes clashing with
/// one another the first alone.
void fix_all(CompilationUnit& unit, std::vector<CodeAction>& out);

/// Anchored on a call the compiler diagnosed as naming no function.
void create_from_usage(CompilationUnit& unit,
                       LocalSourceRange selection,
                       std::vector<CodeAction>& out);

/// Anchored on a function definition the compiler found in another
/// function's body, which it skipped.
void nested_definition(CompilationUnit& unit,
                       LocalSourceRange selection,
                       std::vector<CodeAction>& out);

/// Anchored on an unresolved name the compiler corrects to a qualified one.
void using_for_correction(CompilationUnit& unit,
                          LocalSourceRange selection,
                          bool focus_is_header,
                          std::vector<CodeAction>& out);

IncludeInsertion include_insertion(CompilationUnit& unit);

IncludeInsertion include_insertion(llvm::StringRef content,
                                   const LexicalInfo& lexical,
                                   bool module_unit);

/// The edit including `<utility>` for a `std::move` written at `at`; none
/// where `std::move` is declared before it.
std::optional<TextReplacement> utility_include(CompilationUnit& unit, clang::SourceLocation at);

/// Where a new `import` line goes in `content`: after the last import
/// ahead of every other declaration, else after the module declaration;
/// in a file with neither, after its leading directives.
std::uint32_t import_insertion(llvm::StringRef content, const clang::LangOptions& options);

/// The focus file of `unit` as an importer, as far as the compile has
/// parsed it (only imports preceding `before` are recorded in `imported`
/// when `before` is set); none where its dialect has no named modules, or
/// in a header a module unit's compile includes, which takes no import.
std::optional<Importer> importer_of(CompilationUnit& unit,
                                    std::optional<std::uint32_t> before = std::nullopt);

/// The `import` line reaching what `reach` names from `importer`: for what
/// only the import reaches, or in a file using modules. None where the file
/// includes the header instead, or is a unit of that module itself.
std::optional<std::string> import_line(const index::ModuleReach& reach, const Importer& importer);

/// The focus-file text a range spells when neither end is in a macro.
/// Code actions edit only such text, but where they check an argument the
/// way replaceable_range does: a macro argument may be expanded more than
/// once, a comma an edit brings into it splits it, and the macro's own
/// tokens around it change what the edit means.
std::optional<LocalSourceRange> editable_range(CompilationUnit& unit, clang::SourceRange range);

/// The text a source range spells when neither end is in a macro, in
/// whichever file it lies but a builtin buffer.
std::optional<llvm::StringRef> spelled_text(CompilationUnit& unit, clang::SourceRange range);

/// editable_range in any file the compile read that the user edits: the
/// focus file, or one that is no library's (CompilationUnit::in_library).
std::optional<FileRange> editable_file_range(CompilationUnit& unit, clang::SourceRange range);

/// A replacement in a file the compile read.
struct Edit {
    clang::FileID file;
    TextReplacement replacement;
};

/// `edits` as `action` carries them: the focus file's in its edits, every
/// other file's in its file edits, at the text the compile read.
void add_edits(CompilationUnit& unit, CodeAction& action, std::vector<Edit> edits);

/// Whether a preprocessor directive stands in `range` of the text `lexical`
/// scanned: a conditional there holds code other configurations compile,
/// and any other directive reaches past the code around it.
bool holds_directive(const LexicalInfo& lexical, LocalSourceRange range);

/// Whether a conditional directive (`#if`, `#else`, `#endif`) stands in
/// `range` of the text `lexical` scanned: its text is no block to move or
/// remove whole.
bool splits_conditional(const LexicalInfo& lexical, LocalSourceRange range);

/// The range removing a declaration spanning `range` of `content` takes,
/// `lexical` and `comments` the text's: with the `;` ending it, and its
/// whole lines, with the comments directly above it, when nothing else
/// stands on them; else its text alone. Nullopt when a directive stands in
/// it, or a comma after it shares its statement with another declarator.
std::optional<LocalSourceRange> declaration_removal(llvm::StringRef content,
                                                    const LexicalInfo& lexical,
                                                    llvm::ArrayRef<LexicalInfo::Comment> comments,
                                                    LocalSourceRange range);

/// The range removing `range` of `content` takes: its whole lines when
/// nothing else stands on them, with a blank line after them where one
/// stands before, else the range with the blanks after it.
LocalSourceRange removed_text(llvm::StringRef content, LocalSourceRange range);

/// The text of a declaration in its file, `decl` its outermost written
/// declaration (written_declaration): from the attribute specifiers before
/// it, which its range leaves out, through its last token. Nullopt when it
/// spans a macro or another file.
std::optional<FileRange> declaration_extent(CompilationUnit& unit, const clang::Decl* decl);

/// The lines a declaration owns in its file, `decl` its outermost written
/// declaration (written_declaration): the attribute specifiers and the
/// comments directly above it through the end of its last line. Nullopt
/// when it spans a macro or another file, or when a conditional open where
/// the lines start turns or ends in them: they start in one configuration
/// alone.
std::optional<FileRange> declaration_lines(CompilationUnit& unit, const clang::Decl* decl);

/// The lines of the focus file holding `offsets`, as a reason names them:
/// "line 4", "lines 4, 8", the first three and "and more" past them.
std::string focus_lines(CompilationUnit& unit, llvm::ArrayRef<std::uint32_t> offsets);

/// The entity a found declaration denotes: through using-declarations and
/// namespace aliases, a class template as its pattern and an injected
/// class name as its class.
const clang::Decl* entity_of(const clang::NamedDecl* decl);

/// `text` to replace `range` of the focus file, a space added on a side
/// where it would otherwise run into the token written flush against the
/// range (`a` `b`, `-` `-`, `/` `*`); an empty `text` is a space when the
/// tokens on both sides would run together.
std::string separated(CompilationUnit& unit, LocalSourceRange range, std::string text);

/// The whitespace opening the line containing `offset`.
llvm::StringRef line_indent(llvm::StringRef content, std::uint32_t offset);

/// `text`, code in `dialect`, with each line after its first moved from
/// the indentation `from` to `to`: `from` taken off its start and `to` put
/// on unless the line is blank. A line a raw string goes on stays as it is.
std::string reindented(llvm::StringRef text,
                       llvm::StringRef from,
                       llvm::StringRef to,
                       const clang::LangOptions& dialect);

bool is_cv(TokenKind kind);

/// Whether a block declares something at its own scope: a label added
/// after the declaration would jump past it, and the block's braces end
/// its lifetime.
bool declares_in_scope(const clang::CompoundStmt* block);

/// The statement `statement` ends with: an `if`'s last branch, a loop's
/// body; null for any other.
const clang::Stmt* trailing_statement(const clang::Stmt* statement);

/// Whether an `else` written right after `statement` would belong to an
/// `if` inside it: it ends with an `if` that has no `else`.
bool takes_else(const clang::Stmt* statement);

/// The range of a statement through the `;` ending it, which the range of
/// an expression, an `asm` statement, a jump or a `do` loop, or of a
/// statement ending in one, leaves out.
clang::SourceRange with_semicolon(CompilationUnit& unit, const clang::Stmt* statement);

/// Whether a context is a file scope a definition is written at: the
/// translation unit, a namespace, a linkage specification or an export
/// block.
bool at_file_scope(const clang::DeclContext* context);

/// The qualifier ("ns::S::") spelling members of `target` from inside
/// `from`: the named contexts of `target` not enclosing `from`. Class
/// templates spell their parameters as arguments ("S<T>::").
std::string qualifier_at(const clang::DeclContext* target, const clang::DeclContext* from);

/// A name written in C++ text clang printed, a type's: its components as
/// `::` joins them.
struct PrintedName {
    LocalSourceRange range;
    llvm::SmallVector<llvm::StringRef, 4> components;

    /// It comes after `::`, `.` or `->`: a component of a name or an
    /// expression already begun.
    bool continues = false;
};

/// The names `text` writes, lexed in `dialect`; a literal's text names
/// nothing.
std::vector<PrintedName> printed_names(llvm::StringRef text, const clang::LangOptions& dialect);

/// A type spelled for `from`, declaring `name` when one is given
/// ("int (*name)(int)"): each name drops the namespaces enclosing `from`
/// as far as it still finds its entity there, and the compiler's internal
/// names become the standard ones `from` sees declared before `at`, which
/// is no later than where the text goes. Nullopt for a type `from` cannot
/// name: a lambda or unnamed type, another function's local type, a member
/// type the text has no access to. The text has the access of `access`,
/// `from` when null: an out-of-line member definition has its class's.
std::optional<std::string> type_name(clang::ASTContext& context,
                                     clang::QualType type,
                                     const clang::DeclContext* from,
                                     clang::SourceLocation at,
                                     llvm::StringRef name = {},
                                     const clang::DeclContext* access = nullptr);

/// "template <...>" heads of the class templates enclosing `decl` up to
/// `from`, outermost first, one per line, the parameters spelled without
/// their defaults; empty when none.
std::string template_heads(CompilationUnit& unit,
                           const clang::Decl* decl,
                           const clang::DeclContext* from);

/// A member declaration and the access it is declared with: its lines
/// indented as within the class body, which adds its own indentation.
struct Member {
    clang::AccessSpecifier access;
    std::string text;
};

/// `members` appended to the class body in their order, each line on the
/// body's own indentation, under an access label wherever the access
/// changes from the one the body ends in; nullopt when the class head or
/// brace is spelled by a macro, or lies in a file the user does not edit.
std::optional<Edit> insert_members(CompilationUnit& unit,
                                   const clang::CXXRecordDecl* record,
                                   llvm::ArrayRef<Member> members);

/// Visit the focus file's declarations at file scope — the translation
/// unit's and, descending, those of namespaces, linkage specifications and
/// export blocks — in source order.
void for_each_file_scope_decl(CompilationUnit& unit,
                              llvm::function_ref<void(const clang::Decl*)> visit);

/// A name the focus file writes for a declaration, outside instantiations:
/// the reference, the node writing it, where the user sees it, and the
/// offset of its token, which a name a macro expansion writes has none of.
struct WrittenName {
    Reference reference;
    const SemanticNode* node;
    std::uint32_t seen;
    std::optional<std::uint32_t> offset;
};

/// Every name the focus file writes in `range`, as its token or a macro's
/// expansion shows it there.
std::vector<WrittenName> written_names(CompilationUnit& unit, LocalSourceRange range);

/// `decl` with the `extern "C"` and `export` written without braces
/// around it, whose text they head (`export extern "C" void f();`).
const clang::Decl* with_unbraced_wrapper(const clang::Decl* decl);

/// The declaration at file scope holding `offset` of the focus file
/// (for_each_file_scope_decl), with its unbraced wrapper; null outside
/// every one.
const clang::Decl* file_scope_decl_at(CompilationUnit& unit, std::uint32_t offset);

/// The definitions of `record`'s member functions written out of line at
/// file scope in the focus file, in file order.
std::vector<const clang::FunctionDecl*> out_of_line_definitions(CompilationUnit& unit,
                                                                const clang::CXXRecordDecl* record);

/// The function's outermost written declaration: the function template
/// when it is one.
const clang::Decl* written_declaration(const clang::FunctionDecl* decl);

/// The declarations a use of `decl` needs ahead of it: its first
/// declaration, and its definition when the use may need what only the
/// definition says — a complete type, a deduced return type, a value for
/// constant evaluation — along with the definitions of the class types
/// it passes or holds by value, in arrays too, or an alias names.
llvm::SmallVector<const clang::Decl*, 4> requirements(clang::ASTContext& context,
                                                      const clang::NamedDecl* decl);

/// A namespace's block written at file scope: `namespace a::b {`, or the
/// innermost of nested blocks `namespace a { namespace b {`.
struct NamespaceBlock {
    /// The names of the namespaces it is in from file scope, its own last.
    llvm::SmallVector<llvm::StringRef, 2> names;

    /// The offsets of its `namespace` keyword, or of the `export` before
    /// it, and of its closing brace.
    std::uint32_t begin = 0;
    std::uint32_t close = 0;

    /// What it declares is exported: written `export namespace`, or in an
    /// `export` block or an exported namespace.
    bool exported = false;
};

/// The namespace blocks a file's text writes at file scope, in the order
/// they close; an inline or unnamed one and those inside it left out. The
/// text alone decides: nullopt when its braces do not balance outside its
/// conditionals, an include guard's aside — one a conditional or a macro
/// writes may have opened elsewhere.
std::optional<std::vector<NamespaceBlock>> namespace_blocks(llvm::StringRef content,
                                                            const LexicalInfo& lexical);

/// Whether a conditional other than the include guard is open at
/// `offset` of a file's text: what is written there is compiled in some
/// configurations alone.
bool in_conditional(const LexicalInfo& lexical, std::uint32_t offset);

/// Where text inserted at the end of a block whose closing brace is at
/// `close` goes: at the start of the brace's line when nothing else is
/// on it before the brace, else at the brace on a line of its own.
TextReplacement before_brace(llvm::StringRef content, std::uint32_t close, llvm::StringRef text);

}  // namespace clice::feature::action
