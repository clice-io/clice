module clice:semantic.semantics;

import :compile.compilation;
import :compile.directive;
import :semantic.template_resolver;
import :semantic.symbol;
import :support.prelude;
import :syntax.lexical_scan;
import :syntax.token;

namespace clice {

/// The single currency for "what a token belongs to": the AST node kinds our
/// traversal records, plus preprocessor and lexical entities, flattened into
/// one tagged union (no nested discriminant like wrapping clang::DynTypedNode
/// would introduce). Preprocessor payloads are pointers into the unit's
/// Directive storage, which shares the unit's lifetime, comments into the
/// unit's comments (CompilationUnit::comments); module declarations
/// point into the Semantics' own copy of them.
class SemanticNode {
public:
    enum class Kind : std::uint8_t {
        Decl,
        Stmt,
        TypeLoc,
        NestedNameSpecifierLoc,
        CtorInitializer,
        BaseSpecifier,
        Attr,
        ConceptReference,
        TemplateArgumentLoc,

        /// #define
        MacroDefine,
        /// A macro expansion site or a conditional reference (#ifdef etc.).
        MacroReference,
        /// #undef
        MacroUndef,
        /// #include
        Include,
        /// C++20 module import.
        Import,
        /// A C++20 module declaration (any of its three lexical forms);
        /// neither the AST nor the preprocessor callbacks record it.
        Module,
        /// A comment; it owns no token.
        Comment,
    };

    SemanticNode() = default;

    explicit SemanticNode(const clang::Decl* decl) : storage(decl) {}

    explicit SemanticNode(const clang::Stmt* stmt) : storage(stmt) {}

    explicit SemanticNode(clang::TypeLoc loc) : storage(loc) {}

    explicit SemanticNode(clang::NestedNameSpecifierLoc loc) : storage(loc) {}

    explicit SemanticNode(const clang::CXXCtorInitializer* init) : storage(init) {}

    explicit SemanticNode(const clang::CXXBaseSpecifier* base) : storage(base) {}

    explicit SemanticNode(const clang::Attr* attr) : storage(attr) {}

    explicit SemanticNode(const clang::ConceptReference* reference) : storage(reference) {}

    explicit SemanticNode(clang::TemplateArgumentLoc loc) : storage(loc) {}

    explicit SemanticNode(const MacroRef* macro) : storage(macro) {}

    explicit SemanticNode(const Include* include) : storage(include) {}

    explicit SemanticNode(const Import* import) : storage(import) {}

    explicit SemanticNode(const LexicalInfo::ModuleDeclaration* module) : storage(module) {}

    explicit SemanticNode(const LexicalInfo::Comment* comment) : storage(comment) {}

    Kind kind() const;

    /// Whether this node comes from the AST (as opposed to the preprocessor).
    bool is_ast() const {
        return kind() < Kind::MacroDefine;
    }

    /// Unified access. For Decl/Stmt/Attr subclasses this performs a dyn_cast,
    /// so e.g. `get<clang::VarDecl>()` works; other kinds match exactly.
    /// Returns nullptr when the kind does not match. Pointers to by-value
    /// alternatives (TypeLoc etc.) point into this node's storage.
    template <typename T>
    const T* get() const {
        if constexpr(std::derived_from<T, clang::Decl>) {
            if(auto decl = std::get_if<const clang::Decl*>(&storage)) {
                return llvm::dyn_cast<T>(*decl);
            }
        } else if constexpr(std::derived_from<T, clang::Stmt>) {
            if(auto stmt = std::get_if<const clang::Stmt*>(&storage)) {
                return llvm::dyn_cast<T>(*stmt);
            }
        } else if constexpr(std::same_as<T, clang::TypeLoc>) {
            return std::get_if<clang::TypeLoc>(&storage);
        } else if constexpr(std::same_as<T, clang::NestedNameSpecifierLoc>) {
            return std::get_if<clang::NestedNameSpecifierLoc>(&storage);
        } else if constexpr(std::same_as<T, clang::TemplateArgumentLoc>) {
            return std::get_if<clang::TemplateArgumentLoc>(&storage);
        } else if constexpr(std::same_as<T, clang::CXXCtorInitializer>) {
            if(auto init = std::get_if<const clang::CXXCtorInitializer*>(&storage)) {
                return *init;
            }
        } else if constexpr(std::same_as<T, clang::CXXBaseSpecifier>) {
            if(auto base = std::get_if<const clang::CXXBaseSpecifier*>(&storage)) {
                return *base;
            }
        } else if constexpr(std::derived_from<T, clang::Attr>) {
            if(auto attr = std::get_if<const clang::Attr*>(&storage)) {
                return llvm::dyn_cast<T>(*attr);
            }
        } else if constexpr(std::same_as<T, clang::ConceptReference>) {
            if(auto reference = std::get_if<const clang::ConceptReference*>(&storage)) {
                return *reference;
            }
        } else if constexpr(std::same_as<T, MacroRef>) {
            if(auto macro = std::get_if<const MacroRef*>(&storage)) {
                return *macro;
            }
        } else if constexpr(std::same_as<T, Include>) {
            if(auto include = std::get_if<const Include*>(&storage)) {
                return *include;
            }
        } else if constexpr(std::same_as<T, Import>) {
            if(auto import = std::get_if<const Import*>(&storage)) {
                return *import;
            }
        } else if constexpr(std::same_as<T, LexicalInfo::ModuleDeclaration>) {
            if(auto module = std::get_if<const LexicalInfo::ModuleDeclaration*>(&storage)) {
                return *module;
            }
        } else if constexpr(std::same_as<T, LexicalInfo::Comment>) {
            if(auto comment = std::get_if<const LexicalInfo::Comment*>(&storage)) {
                return *comment;
            }
        } else {
            static_assert(false, "unsupported type for SemanticNode::get");
        }

        return nullptr;
    }

    /// The source range identifying this node: the full range for AST nodes,
    /// the name token for macros, the directive location for includes, the
    /// keyword-to-name range for imports.
    clang::SourceRange source_range() const;

    /// Bridge for consumers still speaking clang::DynTypedNode (the
    /// selection tree's node payload). Only valid for AST kinds.
    clang::DynTypedNode dyn_typed() const;

    /// Visit the active alternative with a callable set.
    template <typename Visitor>
    decltype(auto) visit(Visitor&& visitor) const {
        return std::visit(std::forward<Visitor>(visitor), storage);
    }

private:
    std::variant<const clang::Decl*,
                 const clang::Stmt*,
                 clang::TypeLoc,
                 clang::NestedNameSpecifierLoc,
                 const clang::CXXCtorInitializer*,
                 const clang::CXXBaseSpecifier*,
                 const clang::Attr*,
                 const clang::ConceptReference*,
                 clang::TemplateArgumentLoc,
                 const MacroRef*,
                 const Include*,
                 const Import*,
                 const LexicalInfo::ModuleDeclaration*,
                 const LexicalInfo::Comment*>
        storage;
};

/// Tokens the selection algorithm never counts, by what they lex as:
/// comments and directive ends, semicolons and cvr-qualifiers (the AST
/// does not model their locations).
bool should_ignore_token(TokenKind kind);

/// A declaration a node refers to: the decl, its role, and the location of
/// the token spelling its name — invalid for a use no token spells (an
/// implicit construction or member access). A name written with several
/// tokens also has the location of its last one (see written_name).
struct Reference {
    const clang::NamedDecl* decl;

    RelationKind kind;

    clang::SourceLocation location;

    /// Invalid for a name of one token.
    clang::SourceLocation name_end;

    /// A later piece of a name written apart, an Objective-C selector's (`y`
    /// in `[shape setX:1 y:2]`): it spells the name, but the use is the
    /// first piece's.
    bool later_piece = false;

    /// The class a construction is written with, where the name calls the
    /// constructor another reference there names (`Widget` of `Widget(1)`):
    /// the name still refers to the class, but stands for the constructor.
    bool outranked = false;
};

/// A name occurrence a node gives rise to: the decl the written name refers
/// to, its role, and the name's first and last token — the references whose
/// location is valid.
struct NameOccurrence {
    const clang::NamedDecl* decl;

    RelationKind kind;

    clang::SourceLocation location;

    /// Invalid for a name of one token.
    clang::SourceLocation name_end;

    /// As Reference::later_piece.
    bool later_piece = false;

    /// As Reference::outranked.
    bool outranked = false;

    /// Whether the decl owns every token of the name, a name nested in it
    /// (`Foo` of `~Foo`) included. A conversion function owns its
    /// `operator` keyword alone: the type its name embeds is a reference
    /// of its own.
    bool owns_whole_name() const;
};

/// Every declaration `node` refers to — the single implementation of
/// "node → referenced decl" (the distilled content of the former
/// SemanticVisitor visit methods). Semantic tokens, the indexer
/// and hover consume the spelled subset through resolve_occurrences.
///
/// Dependent names (typename T::type, dependent members, dependent using
/// declarations) resolve through the template resolver into Guess
/// references; without a resolver they produce nothing. An unresolved
/// lookup refers to the overloads it found as Candidates, and to what the
/// resolver adds through argument-dependent lookup as Guesses. Instantiation
/// decl heads produce no declaration reference (their locations repeat
/// the pattern), but nodes inside instantiated bodies deliberately do:
/// each instantiation acts as an implementation of the duck-typed
/// template, so a dependent name classifies as its actual resolutions —
/// see the "Instantiations as Implementations" section of the template
/// resolver design doc.
llvm::SmallVector<Reference, 2> resolve_references(const SemanticNode& node,
                                                   types::TemplateResolver* resolver = nullptr);

/// The `new` / `delete` keyword of an allocation expression beginning at
/// `begin`, past the `::` of a global-qualified one.
clang::SourceLocation keyword_after_scope(const clang::ASTContext& context,
                                          clang::SourceLocation begin,
                                          bool global_qualified);

/// The tokens a written name spans: an operator, conversion or literal
/// operator name spelled with `operator` through its last token, a
/// destructor's `~` through its class name (its template arguments are
/// references of their own), any other name its one token. An operator
/// used through its symbol (`a == b`, `a[i]`) is that token alone.
clang::SourceRange written_name(const clang::DeclarationNameInfo& name,
                                const clang::ASTContext& context);

class Semantics;

struct SemanticsOptions {
    /// Traverse everything the unit parsed, the whole-TU shape the index
    /// build reads: each AST node goes to `visit` as the traversal reaches
    /// it, readable with its ancestors through the Semantics handed along,
    /// which holds that path alone — a whole unit's millions of nodes are
    /// never held at once, and the Semantics built holds the directives
    /// alone. It reads no tokens, so it builds on a compile that collected
    /// none. Once its compile is asked to stop (CompilationUnit::stopped), it
    /// enters no more declarations and no more instantiations: what it built
    /// is to be dropped. Without it only the focus file's top-level decls are
    /// traversed — the shape features consume, cached on the unit, owning the
    /// focus file's spelled tokens, built whole whatever stops.
    bool all_files = false;

    /// With all_files, each AST node as the traversal reaches it.
    llvm::function_ref<void(const Semantics& path, std::uint32_t index)> visit;

    /// With all_files, also traverse these definitions the unit
    /// instantiated (CompilationUnit::instantiations), each a root of its
    /// own after the written declarations, its nodes flagged
    /// in_instantiation and handed to `visit` between the root's `enter`
    /// and `leave`. An implicit definition (a lambda's call operator) has no
    /// node of its own: its children are its first nodes. Nor has a class:
    /// the types its members declare are (decls::member_types). A local
    /// class is no root: its function's walk holds it.
    llvm::ArrayRef<const clang::Decl*> instantiations;

    llvm::function_ref<void(const clang::Decl* root)> enter;

    llvm::function_ref<void(const clang::Decl* root)> leave;

    /// When given, only class members whose location satisfies it are
    /// traversed for a class instantiation.
    llvm::function_ref<bool(clang::SourceLocation member)> member_included;

    /// With all_files, the written declarations to traverse in place of
    /// everything the unit parsed: a Content compile's own have the shape
    /// features share.
    std::optional<llvm::ArrayRef<const clang::Decl*>> written;

    /// With all_files, traverse the bodies and constructor initializers of
    /// the functions written in the files whose bodies the index leaves out
    /// (CompilationUnit::indexes_bodies) too.
    /// Without, their declarations alone: what they name inside is a
    /// library's own, which only a reader of its code asks about.
    bool every_body = true;
};

/// The semantic map of the focus file, built once after a successful
/// parse: selection, the features answering from the AST and the TU index
/// build read it rather than traverse the AST themselves.
///
/// It stores only structure — the recorded nodes and which spelled token
/// belongs to which node. Everything semantic (referenced decls, relations,
/// symbol identity) is derived on demand by the resolve_* function family:
/// the AST itself remains the single source of truth.
///
/// The map deliberately covers only what the live AST covers. Content the
/// compile consumed as immutable state (the preamble's directives under a
/// PCH) is served by results precomputed at PCH build time and merged per
/// feature. Do not try to reconstruct it here: serialized entries cannot
/// become AST nodes. A global module fragment's declarations, which the
/// compile reads back from its PCH, are AST nodes of the file's own.
class Semantics {
public:
    constexpr static std::uint32_t invalid = static_cast<std::uint32_t>(-1);

    Semantics() = default;

    /// Move-only: nodes store payload pointers into the owned LexicalInfo,
    /// so a copy would silently keep pointing into the original.
    Semantics(const Semantics&) = delete;
    Semantics& operator=(const Semantics&) = delete;
    Semantics(Semantics&&) = default;
    Semantics& operator=(Semantics&&) = default;

    struct NodeFlags {
        /// The node belongs to a template instantiation rather than the
        /// written template, so its locations point into the pattern.
        /// Instantiations reach the table as the specializations explicit
        /// instantiation directives create (the directive itself, an
        /// ExplicitInstantiationDecl, stays unflagged).
        bool in_instantiation : 1 = false;
    };

    struct Node {
        SemanticNode node;

        /// Index of the parent node. `invalid` for top-level AST nodes and,
        /// for now, for all preprocessor nodes.
        std::uint32_t parent = invalid;

        /// One past the last index of this node's subtree in the pre-order
        /// AST segment; node j is a descendant of i iff i < j < subtree_end.
        std::uint32_t subtree_end = invalid;

        /// Number of spelled tokens this node owns. A selection covering
        /// fewer than `owned` of them selects the node only partially.
        std::uint32_t owned = 0;

        NodeFlags flags;
    };

    /// Build the semantics of the unit: one full traversal taking tokens
    /// innermost-first, plus one pass over the preprocessor directives.
    static Semantics build(CompilationUnit& unit, SemanticsOptions options = {});

    /// The shape features share, what CompilationUnit::get builds.
    explicit Semantics(CompilationUnit& unit) : Semantics(build(unit)) {}

    /// All recorded nodes in one index space: first the AST segment in DFS
    /// pre-order (a parent always precedes its children), then preprocessor
    /// nodes in source order. The whole-TU shape keeps no AST segment: while
    /// it is built, the nodes are the path to the one visited.
    llvm::ArrayRef<Node> node_entries() const {
        return nodes;
    }

    const Node& node(std::uint32_t index) const {
        return nodes[index];
    }

    /// The spelled tokens of the focus file, its lexical scan's (a view,
    /// not a copy); empty for the whole-TU shape. They cover the whole file
    /// even under a preamble PCH — what the PCH consumes is the preamble's
    /// directives (those travel through the pch.idx index instead) and its
    /// AST, not its spelling.
    llvm::ArrayRef<Token> spelled_tokens() const {
        return tokens;
    }

    /// Whether spelled token `index` was preprocessed away to nothing
    /// (a disabled region or an empty expansion).
    bool token_preprocessed_away(std::uint32_t index) const {
        return pp_ignored[index];
    }

    /// The nodes owning spelled token `index`. Almost always a single node;
    /// macro names may map to several.
    llvm::ArrayRef<std::uint32_t> owners(std::uint32_t index) const {
        return llvm::ArrayRef(owner_nodes)
            .slice(owner_begin[index], owner_begin[index + 1] - owner_begin[index]);
    }

    /// The focus file's module declarations, already cross-checked
    /// against the compiled module (bogus lexical matches are dropped at
    /// build time). The same objects back the Module nodes.
    llvm::ArrayRef<LexicalInfo::ModuleDeclaration> module_declarations() const {
        return modules;
    }

private:
    friend class SemanticsBuilder;

    std::vector<Node> nodes;

    llvm::ArrayRef<Token> tokens;

    /// Per spelled token, whether it was preprocessed to nothing (a view
    /// into the unit's tokens, like `tokens`).
    llvm::ArrayRef<bool> pp_ignored;

    /// CSR layout: the owners of token i are
    /// owner_nodes[owner_begin[i] .. owner_begin[i + 1]).
    std::vector<std::uint32_t> owner_begin;
    std::vector<std::uint32_t> owner_nodes;

    /// The focus file's module declarations the compile confirms; Module
    /// nodes point into this storage.
    std::vector<LexicalInfo::ModuleDeclaration> modules;
};

/// resolve_references with tree context: a dependent name that is the
/// callee of a call (found through the node's parent chain) has its
/// candidate set filtered by the call's arity; the class a construction is
/// written with is outranked by the constructor its name calls
/// (Reference::outranked), and the parenthesis or brace of such a
/// construction leads to the constructor without referring to it
/// (RelationKind::Implied).
llvm::SmallVector<Reference, 2> resolve_references(const Semantics& semantics,
                                                   std::uint32_t index,
                                                   types::TemplateResolver* resolver = nullptr);

/// The constructors the type node `index` writes calls by its name, when
/// it is the type a construction is written with — `Widget` of `Widget(1)`,
/// `new Widget(1)` and `: Widget(1)`, inside a template the constructors
/// the construction may call — each referenced at the name, which the
/// construction's parenthesis leads to; none for any other node.
llvm::SmallVector<Reference, 2> named_calls(const Semantics& semantics, std::uint32_t index);

/// Where the construction node `index` holds is written when the name of the
/// type it constructs calls its constructor — `Widget` of `Widget(1)`,
/// `new Widget(1)` and `: Widget(1)` — rather than at its parenthesis or
/// brace; invalid when no name calls it.
clang::SourceLocation calling_name(const Semantics& semantics, std::uint32_t index);

/// The Objective-C method the `@selector` of node `index` names: the one of
/// its selector the class answers whose method it is written in
/// (decls::objc_selector_method); null outside a method.
const clang::ObjCMethodDecl* objc_selector_target(const Semantics& semantics, std::uint32_t index);

/// The references of node `index` that a token spells, as name occurrences.
llvm::SmallVector<NameOccurrence, 2>
    resolve_occurrences(const Semantics& semantics,
                        std::uint32_t index,
                        types::TemplateResolver* resolver = nullptr);

/// Whether node `index`, a name used as an expression, is written there:
/// a member a constructor's initializer or a designator initializes, the
/// target of an assignment or compound assignment, the operand of an
/// increment or decrement (overloaded operators included), an argument
/// bound to a mutable lvalue reference parameter (the ones inlay hints mark
/// with `&`) other than a forwarding reference, which binds anything, or
/// one whose address is passed as a pointer to non-const, an array's by
/// decaying. The object of a member access or call, the left operand of any
/// other operator and any other address taken are not written.
bool is_written(const Semantics& semantics, std::uint32_t index);

}  // namespace clice
