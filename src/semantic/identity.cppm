/// Declaration identity: the entity hash that keys the symbol index, equal
/// across translation units and processes for declarations the compiler
/// would merge as one entity (ASTContext::isSameEntity), and different for
/// declarations it keeps apart (overloads, template heads, constraints,
/// specialization arguments). The rules live in the identity objective
/// document; this header only names the pieces.

module clice:semantic.identity;

import :compile.compilation;
import :support.prelude;

namespace clice {

/// One per compilation: every hash is memoized for the life of the AST, so
/// each declaration, canonical type and expression is encoded once.
class EntityTable {
public:
    explicit EntityTable(CompilationUnit& unit) : unit(unit) {}

    EntityTable(const EntityTable&) = delete;
    EntityTable& operator=(const EntityTable&) = delete;

    /// The entity of a declaration as given. Occurrences normalize first
    /// (decls::normalize) so every redeclaration and instantiation of a
    /// symbol shares one hash; contexts, types and expressions pass the
    /// declaration they actually refer to, which keeps a specialization
    /// apart from its template.
    std::uint64_t entity(const clang::NamedDecl* decl);

    /// The entity of the method of `selector` an Objective-C class has,
    /// whether or not this unit sees it: another unit's @implementation may
    /// write it alone. A class's method is named by the class and the
    /// selector, wherever it is written.
    std::uint64_t objc_method(const clang::ObjCInterfaceDecl& objc_class,
                              clang::Selector selector,
                              bool instance);

    /// The entity of a macro definition: its name and what it is defined
    /// to — its parameters and replacement tokens —, whichever file defines
    /// it. Build systems write each target's definitions into a file of its
    /// own (Unreal's Definitions.h, one per module), and editors open
    /// non-UTF-8 headers as UTF-8 buffers with different byte offsets than
    /// disk: keeping the place out of the hash keeps both aligned. Files
    /// defining a name alike define one macro, as programs each defining
    /// `main` define one function. A builtin or command-line macro has no
    /// file and is its name, with which of the two defines it
    /// (predefined_macro).
    std::uint64_t entity(const clang::MacroInfo* macro);

    /// The entity of the macro `name` no file defines: the command line's
    /// (`-D`) or the compiler's own, as entity() names it.
    static std::uint64_t predefined_macro(llvm::StringRef name, bool command_line);

    /// What stands for the macro `name` where a directive spells it and no
    /// definition resolves it (Directive::unresolved_macros): one entity per
    /// name, whatever defines it elsewhere.
    static std::uint64_t unresolved_macro(llvm::StringRef name);

    /// The entity of a named module, from its full name.
    static std::uint64_t module_entity(llvm::StringRef name);

    /// The entity of the symbol a declaration is named in — its enclosing
    /// named namespace, class, enum or function, normalized like an
    /// occurrence's symbol — or 0 at the translation unit and for
    /// C-linkage declarations, which every namespace shares. This is the
    /// chain a qualified name is spelled with; unlike the context inside
    /// an entity it skips anonymous namespaces and knows no modules.
    std::uint64_t parent(const clang::NamedDecl* decl);

    /// The hash of a type, taken canonically: equal across translation
    /// units, as the entities it names are.
    std::uint64_t type_hash(clang::QualType type);

private:
    /// The hash of an expression: clang's canonical profile with stable
    /// leaves (ExprHasher).
    std::uint64_t expr_hash(const clang::Expr* expr);

    class Hasher;
    class Leaves;

    void add_module(Hasher& hasher, const clang::Decl* decl);
    void add_context(Hasher& hasher, const clang::Decl* decl);
    void add_self(Hasher& hasher, const clang::NamedDecl* decl);
    void add_objc_method(Hasher& hasher, clang::Selector selector, bool instance);
    void add_function(Hasher& hasher, const clang::FunctionDecl* function);
    void add_location(Hasher& hasher, clang::SourceLocation location);
    std::uint64_t macro_history(clang::SourceLocation location);
    void add_path(Hasher& hasher, clang::SourceLocation location);
    void add_place(Hasher& hasher, FileOffset position);
    IdentityPlace identity_place(FileOffset position);
    void add_declaration_name(Hasher& hasher, clang::DeclarationName name);
    void add_type(Hasher& hasher, clang::QualType type);
    void add_expr(Hasher& hasher, const clang::Expr* expr);
    void add_nested_name_specifier(Hasher& hasher, clang::NestedNameSpecifier specifier);
    void add_template_name(Hasher& hasher, clang::TemplateName name);
    void add_template_argument(Hasher& hasher, const clang::TemplateArgument& argument);
    void add_template_arguments(Hasher& hasher, llvm::ArrayRef<clang::TemplateArgument> arguments);
    void add_template_head(Hasher& hasher, const clang::TemplateParameterList* parameters);
    void add_value(Hasher& hasher, const clang::APValue& value);

    CompilationUnit& unit;

    llvm::DenseMap<const clang::Decl*, std::uint64_t> entities;
    llvm::DenseSet<const clang::Decl*> in_progress;
    llvm::DenseMap<const void*, std::uint64_t> types;
    llvm::DenseMap<const clang::Expr*, std::uint64_t> exprs;
    llvm::DenseMap<clang::SourceLocation, std::uint64_t> histories;
    llvm::DenseMap<const clang::MacroInfo*, std::uint64_t> macros;
};

}  // namespace clice
