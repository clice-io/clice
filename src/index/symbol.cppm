/// The index vocabulary: entry and symbol types shared by every layer —
/// builders accumulate them, blob readers hand them out, the project
/// table stores them.

module clice:index.symbol;

import :semantic.symbol;
import :semantic.token_class;
import :support.prelude;
import :syntax.token;

namespace clice::index {

using Range = LocalSourceRange;
using SymbolHash = std::uint64_t;

/// Identity of one variant of a file's index: xxh3_64 over the encoded
/// single-variant blob bytes the worker produced. Encoding is canonical
/// and deterministic, so two compilation contexts whose preprocessing of
/// the file agrees produce byte-identical blobs and share one identity.
using VariantHash = std::uint64_t;

/// The identity of one resolution — the records one instantiated definition or
/// macro expansion resolves in one file (resolution_hash).
using ResolutionHash = std::uint64_t;

/// The identity of the resolutions a TU uses in one file (use_hash). TUs
/// using the same ones share it, and the file's blob stores them once.
using UseHash = std::uint64_t;

/// The parent of a node whose directive sits in the TU's own file, and
/// node_of's answer for a file entered without a directive: the TU root is
/// not itself a node.
constexpr inline std::uint32_t no_node = ~0u;

/// One include directive of an include tree: which file it names, in
/// which file it sits (the parent node's file at `line`), and whether the
/// preprocessor entered the file there. Multiple entries of one file
/// (headers without guards) are distinct nodes; so is a directive whose
/// target was skipped (guarded or `#pragma once`, entered earlier) — an
/// edge of the document with no file entry behind it. The same nodes
/// travel in the TU index and persist in the manifest; only `file`
/// changes meaning at merge: a TU-local path id in the TU index, a
/// FileVersion id (VersionID::raw) in a manifest.
struct IncludeNode {
    std::uint32_t file = 0;

    /// Index of the including node.
    std::uint32_t parent = no_node;

    /// 1-based line of the include directive in the parent.
    std::uint32_t line = 0;

    /// The directive did not enter the file: nothing hangs off this node
    /// and node_of never answers it.
    bool skipped = false;

    /// The braces the macros the parent expanded before the directive open,
    /// net: beside those its text opens there, the scope the file is
    /// entered in, which a macro opens in `BEGIN_API` / `#include` /
    /// `END_API` (glibc's `__BEGIN_DECLS`).
    std::int32_t macro_braces = 0;

    /// Non-canonical compiler-seen spelling of the included file: 0 when
    /// canonical; 1-based index into `spelled_paths` in IncludeTree/TUIndex,
    /// or alias `SpellingID::raw` in memory in PreprocessedTree/TUManifest.
    std::uint32_t spelled = 0;

    friend bool operator==(const IncludeNode&, const IncludeNode&) = default;
};

/// Visibility scope of a symbol, determining which level of the multi-level
/// symbol table stores it.
enum class SymbolScope : std::uint8_t {
    /// Can be referenced from any TU (external or module linkage). Stored
    /// in ProjectIndex, whose reference bitmaps list the files holding its
    /// entries.
    External = 0,
    /// Can be referenced across files within one TU but not across TUs
    /// (internal linkage: static, anonymous namespace). Stored in the
    /// shards holding its entries; once several files hold them, the
    /// project index keeps a record of those files.
    Internal = 1,
    /// Declared inside a function (local variables, parameters, labels,
    /// local classes). Stored in the defining file's Shard blob; one another
    /// file names — through an instantiation, a macro expansion, or a local
    /// class a function returns — has a record as an Internal one.
    FunctionLocal = 2,
};

struct Relation {
    /// The raw enum rather than the RelationKind wrapper: the wrapper's
    /// constructors hide it from reflection, and reflection is what lets a
    /// relation vector persist as one contiguous struct vector.
    RelationKind::Kind kind = RelationKind::Invalid;

    LocalSourceRange range;

    SymbolHash target;

    constexpr void set_extent(LocalSourceRange range) {
        target = std::bit_cast<SymbolHash>(range);
    }

    constexpr auto extent() const {
        return std::bit_cast<LocalSourceRange>(target);
    }
};

struct Occurrence {
    Range range;

    /// Hash of the symbol this occurrence names.
    SymbolHash target;

    friend bool operator==(const Occurrence&, const Occurrence&) = default;
};

/// One file's index while a build accumulates it; encoded into a shard
/// blob (index/shard.cppm) at build end and consumed as bytes from then on.
struct FileIndex {
    /// The braces matter: `FileIndex{}` would otherwise copy-initialize
    /// this member from an empty list, which DenseMap's explicit default
    /// constructor rejects.
    llvm::DenseMap<SymbolHash, std::vector<Relation>> relations{};

    std::vector<Occurrence> occurrences;

    bool empty() const {
        return occurrences.empty() && relations.empty();
    }
};

/// What the symbol table records about a symbol beyond its name and kind.
/// Each translation unit reports the bits it saw and the symbol record
/// keeps the union, so a set bit means "some unit saw this" — but
/// HasDefinition and SpelledInMacro.
enum class SymbolFlags : std::uint16_t {
    None = 0,
    /// The source answering knows a definition; without it the symbol is
    /// declaration-only there. Never stored: a symbol table sets it for a
    /// symbol some file defines (Symbol::view), a shard for a local symbol
    /// its own entries define.
    HasDefinition = 1 << 0,
    /// A template pattern, partial specializations included.
    Template = 1 << 1,
    /// An explicit or partial specialization; `Symbol::args` spells its
    /// arguments.
    Specialization = 1 << 2,
    Deprecated = 1 << 3,
    /// An inline namespace: qualified names skip it, as lookup does.
    InlineNamespace = 1 << 4,
    /// No name of its own; `Symbol::name` holds a presentation such as
    /// "(anonymous struct)".
    Unnamed = 1 << 5,
    /// Every declaration's name token comes out of a macro expansion, so no
    /// written source spells the name: set while every unit reporting the
    /// symbol says so.
    SpelledInMacro = 1 << 6,
    /// The canonical declaration sits in a system header.
    SystemHeader = 1 << 7,
    /// Offered by unqualified code completion from the index: declared at
    /// namespace scope, an enumerator of an unscoped enum there or in a
    /// class, or a macro other than an include guard. Members are completed
    /// after `.` by Sema and specializations share their template's name.
    Completable = 1 << 8,
    /// Three bits holding the NameForm.
    FormMask = 7 << 9,
    /// Exported by its module (decls::is_exported).
    Exported = 1 << 12,
    /// An anonymous struct or union, or an unscoped enum without a name:
    /// the enclosing scope names its members.
    AnonymousScope = 1 << 13,
    /// Declared in an anonymous namespace inside the scope its qualified
    /// name starts from, which the parent chain skips.
    AnonymousNamespace = 1 << 14,
    /// A template parameter.
    TemplateParameter = 1 << 15,
};

constexpr SymbolFlags operator|(SymbolFlags lhs, SymbolFlags rhs) {
    return static_cast<SymbolFlags>(static_cast<std::uint16_t>(lhs) |
                                    static_cast<std::uint16_t>(rhs));
}

constexpr SymbolFlags& operator|=(SymbolFlags& lhs, SymbolFlags rhs) {
    return lhs = lhs | rhs;
}

constexpr bool has_flag(SymbolFlags flags, SymbolFlags bit) {
    return (static_cast<std::uint16_t>(flags) & static_cast<std::uint16_t>(bit)) != 0;
}

/// Whether a qualified name skips this container, as lookup does.
constexpr bool transparent_scope(SymbolFlags flags) {
    return has_flag(flags, SymbolFlags::InlineNamespace) ||
           has_flag(flags, SymbolFlags::AnonymousScope);
}

/// Visit the scopes a qualified name spells above the symbol `hash`, whose
/// parent is `parent`, innermost first — the transparent ones skipped —
/// until `visit` returns false. `lookup` gives a scope (anything with its
/// `flags` and `parent`), nullopt for one it does not know, which ends the
/// walk; so does a cycle, which a persisted parent column can hold.
template <typename Lookup, typename Visit>
void for_each_spelled_scope(SymbolHash hash, SymbolHash parent, Lookup&& lookup, Visit&& visit) {
    llvm::SmallDenseSet<SymbolHash, 8> visited = {hash};
    while(parent != 0 && visited.insert(parent).second) {
        auto scope = lookup(parent);
        if(!scope) {
            return;
        }
        auto next = scope->parent;
        if(!transparent_scope(scope->flags) && !visit(parent, *scope)) {
            return;
        }
        parent = next;
    }
}

/// The shape of a declaration's name, for consumers that treat special
/// names apart from identifiers (a destructor's `~`, an operator's
/// spelling).
enum class NameForm : std::uint8_t {
    Identifier = 0,
    Constructor,
    Destructor,
    Conversion,
    Operator,
    Literal,
    /// Deduction guides, using-directives and other names no consumer
    /// tells apart.
    Other,
    /// An Objective-C method's selector (`setX:y:`).
    Selector,
};

constexpr SymbolFlags with_form(SymbolFlags flags, NameForm form) {
    return static_cast<SymbolFlags>(
        (static_cast<std::uint16_t>(flags) & ~static_cast<std::uint16_t>(SymbolFlags::FormMask)) |
        (static_cast<std::uint16_t>(form) << 9));
}

constexpr NameForm name_form(SymbolFlags flags) {
    return static_cast<NameForm>(
        (static_cast<std::uint16_t>(flags) & static_cast<std::uint16_t>(SymbolFlags::FormMask)) >>
        9);
}

/// No canonical file: the symbol has entries but none of them declares it.
constexpr inline std::uint32_t no_file = ~0u;

/// A symbol's facts as a blob reader hands them out; the strings borrow
/// the blob's bytes.
struct SymbolView {
    llvm::StringRef name;
    llvm::StringRef args;
    llvm::StringRef signature;
    SymbolHash parent = 0;
    SymbolKind kind;
    SymbolScope scope = SymbolScope::External;
    SymbolFlags flags = SymbolFlags::None;

    /// A file declaring the symbol: the lowest of those defining it, else of
    /// those declaring it; `no_file` when the source answering knows none.
    std::uint32_t file = no_file;
    TokenClass token_class;
};

/// A symbol in a symbol table: what it is, and the files holding its
/// entries — a unit's files as the path ids of its TU index, every unit's
/// as the path ids of the project index.
struct Symbol {
    /// The symbol's own name: an identifier, or the rendering of a special
    /// name ("~Foo", "operator<<", "operator int"). A presentation for
    /// unnamed entities, marked by SymbolFlags::Unnamed. The qualified
    /// name is the parent chain.
    std::string name;

    /// A specialization's template arguments ("<int, 4>"), shown after the
    /// name; empty otherwise.
    std::string args;

    /// A function's parameters and qualifiers as every feature shows them
    /// (display::call_signature), which tell its overloads apart; empty
    /// for any other symbol.
    std::string signature;

    /// The entity of the enclosing namespace, class, enum or function;
    /// 0 at the translation unit.
    SymbolHash parent = 0;

    SymbolKind kind;

    SymbolScope scope = SymbolScope::External;

    SymbolFlags flags = SymbolFlags::None;

    /// What the symbol's written names show as semantic tokens wherever
    /// they occur (token_class).
    TokenClass token_class;

    /// The files whose entries name the symbol; for one below external
    /// scope also the files whose relations target it (a structured
    /// binding's TypeDefinition relation naming a type the file never
    /// spells), and the ones whose instantiations name it.
    Bitmap reference_files;

    /// The files declaring the symbol, the ones defining it among them.
    Bitmap declaration_files;

    /// The files defining the symbol: one for most, one per file for a C
    /// function a weak and a strong definition give, a name each program
    /// of a project defines (`main`), a namespace's blocks.
    Bitmap definition_files;

    /// For an external symbol, the files whose instantiation shards name
    /// it, which the questions about its references, calls, definitions
    /// and type hierarchy read, not rename or the name search.
    Bitmap instantiation_files;

    /// The module interface units exporting the symbol without declaring it
    /// (RelationKind::Export): the project index's alone, from the shards'
    /// mentions.
    Bitmap export_files;

    /// Whether no file holds an entry of the symbol any more.
    bool in_no_file() const {
        return reference_files.isEmpty() && declaration_files.isEmpty() &&
               instantiation_files.isEmpty();
    }

    /// The view a reader hands out for this entry; the strings borrow it.
    SymbolView view() const {
        auto& declaring = definition_files.isEmpty() ? declaration_files : definition_files;
        return {
            .name = name,
            .args = args,
            .signature = signature,
            .parent = parent,
            .kind = kind,
            .scope = scope,
            .flags = definition_files.isEmpty() ? flags : flags | SymbolFlags::HasDefinition,
            .file = declaring.isEmpty() ? no_file : declaring.minimum(),
            .token_class = token_class,
        };
    }

    friend bool operator==(const Symbol&, const Symbol&) = default;
};

using SymbolTable = llvm::DenseMap<SymbolHash, Symbol>;

/// A symbol as queries hand it out: its hash and its facts, owned — the
/// strings outlive whichever table answered.
struct SymbolInfo {
    SymbolHash hash = 0;
    std::string name;
    std::string args;
    std::string signature;
    SymbolHash parent = 0;
    SymbolKind kind;
    SymbolScope scope = SymbolScope::External;
    SymbolFlags flags = SymbolFlags::None;
    TokenClass token_class;

    static SymbolInfo from(SymbolHash hash, const SymbolView& identity) {
        return {
            .hash = hash,
            .name = identity.name.str(),
            .args = identity.args.str(),
            .signature = identity.signature.str(),
            .parent = identity.parent,
            .kind = identity.kind,
            .scope = identity.scope,
            .flags = identity.flags,
            .token_class = identity.token_class,
        };
    }

    /// The name with a specialization's arguments, as display shows it.
    std::string display_name() const {
        return name + args;
    }
};

}  // namespace clice::index
