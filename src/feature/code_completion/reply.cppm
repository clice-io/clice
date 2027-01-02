/// What a compile's completion makes of each of Sema's replies: the items
/// it offers, matched against the name typed, bundled and ranked.

module clice:feature.code_completion.reply;

import :compile.compilation;
import :feature.code_completion.cursor;
import :feature.code_completion.macro_body;
import :feature.code_completion;
import :semantic.display;
import :support.fuzzy_matcher;
import :support.prelude;
import :syntax.position;
import :syntax.source_text;
import :syntax.token;

namespace clice::feature {

/// An item of the reply and the declaration whose comment documents it,
/// read once the compile is done.
struct Item {
    protocol::CompletionItem item;

    const clang::NamedDecl* documented = nullptr;

    /// Whether the overload supplying `item.sort_text` and `documented` is
    /// deprecated, even after another overload cleared `item.tags`.
    bool best_deprecated = false;

    /// The item turns a `.` member access into `->`.
    bool dot_to_arrow = false;
};

/// One completion a compile answers, as each of Sema's replies reads it:
/// the compile and the point, what is asked, what the replies tell back,
/// and what printing their items shares. A nested run in the whole
/// buffer's compile is a completion of its own.
struct Completing {
    CompilationUnit& unit;

    /// The original focus-file text and its position map (differs from
    /// `unit.focus_file()` when compiling a synthesized macro body).
    SourceText& source;

    /// The text completed in: the focus file's, but in a nested run in the
    /// whole buffer's compile, whose own reads a name at the point.
    llvm::StringRef text;

    std::uint32_t offset;

    PositionEncoding encoding;

    const CodeCompletionOptions& options;

    const CompletionClient& client;

    const CompileCompletion& names;

    /// When completing inside a `#define` replacement list.
    const MacroBody* macro = nullptr;

    /// Non-null when `unit` compiles a synthesized buffer for `macro`.
    const SynthesizedMacro* synthesized = nullptr;

    /// In a nested run, the type the completion's own context expects, by
    /// its hash (EntityTable::type_hash): the whole buffer's compile has no
    /// parse at the point to tell it.
    std::uint64_t expected_type = 0;

    /// Set once an item needs the header of its symbol included (Completion).
    bool& includes_pending;

    /// Set when the reply holds fewer names than there are: the list's
    /// limit cut it, or the index or the loaded files have more of a scope
    /// for the name typed.
    bool& more_names;

    /// The member access Sema reports is a designator's (`{ .`, offsetof's
    /// `.`), which names a field of the class Sema's base type is.
    bool designating = false;

    /// Where `{ .` is an argument of a call whose overloads take different
    /// aggregates there, those a designator may name a field of: Sema's
    /// base type is the first of them.
    llvm::ArrayRef<clang::QualType> aggregates;

    clang::CodeCompletionTUInfo info{std::make_shared<clang::GlobalCodeCompletionAllocator>()};

    std::optional<display::ReadableTypes> readable;

    display::Options display_options = {
        .suppress_unwritten_scope = true,
        .clean_uglified = true,
    };
};

/// One candidate as the item it becomes, before matching and bundling.
struct Candidate {
    std::string label;
    protocol::CompletionItemKind kind;

    /// What accepting inserts; the label when empty.
    std::string insert;
    bool snippet = false;

    /// What the typed prefix is matched against; the label when empty.
    std::string filter;

    /// Overload bundle the candidate joins; none when empty.
    std::string bundle;

    /// What accepting inserts when the candidate's bundle holds more than
    /// it: the call without placeholders. Empty when the candidate
    /// inserts no call.
    std::string bundled_insert;
    bool bundled_snippet = false;

    std::string signature;
    std::string return_type;
    bool deprecated = false;
    bool macro = false;

    /// The declaration whose comment documents the candidate.
    const clang::NamedDecl* documented = nullptr;

    /// Multiplies the score of the name's match: how strongly the context
    /// asks for the candidate.
    float relevance = 1.0F;

    /// Edits elsewhere in the text accepting also makes: a non-contiguous
    /// `.` turned into `->`, an `import`.
    std::vector<TextReplacement> edits;

    /// The candidate turns a `.` member access into `->`.
    bool dot_to_arrow = false;

    /// The symbol whose header accepting must include (ScopeCandidate::symbol).
    std::uint64_t include = 0;

    /// Breaks ties in score: a field's place in a designated initializer, an
    /// initializer's in a constructor's.
    std::optional<std::uint32_t> order;
};

/// The text edit a completion item carries.
using CompletionEdit = std::variant<protocol::TextEdit, protocol::InsertReplaceEdit>;

/// Distinguishes a `.` member from a `->` member of the same name across
/// overload bundles, ranking preselection, deduplication and template
/// instantiation intersection.
inline std::string item_key(bool dot_to_arrow, llvm::StringRef label) {
    return dot_to_arrow ? ("->" + label).str() : label.str();
}

inline std::string& edit_text(CompletionEdit& edit) {
    if(auto* plain = std::get_if<protocol::TextEdit>(&edit)) {
        return plain->new_text;
    }
    return std::get<protocol::InsertReplaceEdit>(edit).new_text;
}

inline std::uint32_t edit_start_line(const CompletionEdit& edit) {
    if(const auto* plain = std::get_if<protocol::TextEdit>(&edit)) {
        return plain->range.start.line;
    }
    return std::get<protocol::InsertReplaceEdit>(edit).insert.start.line;
}

inline void extend_edit_start(CompletionEdit& edit, protocol::Position start) {
    if(auto* plain = std::get_if<protocol::TextEdit>(&edit)) {
        plain->range.start = start;
    } else {
        auto& split = std::get<protocol::InsertReplaceEdit>(edit);
        split.insert.start = start;
        split.replace.start = start;
    }
}

/// The label details of an item standing for `count` overloads of a name.
protocol::CompletionItemLabelDetails bundle_details(std::size_t count);

/// The items one of Sema's replies offers (CodeCompleteConsumer::
/// ProcessCodeCompleteResults), added phase by phase — Sema's candidates,
/// the override declarations, the names of other namespaces, the `import`
/// of an implementation unit — then finished.
class Reply {
public:
    /// The reply to `context`; none where the name at the point maps to no
    /// position.
    static auto open(Completing& completing, clang::CodeCompletionContext& context)
        -> std::optional<Reply>;

    void add_candidates(llvm::MutableArrayRef<clang::CodeCompletionResult> candidates);

    /// In a function-like `#define` replacement list whose parameters are not
    /// declared in the AST (native expansion-point completion or top-level
    /// declaration wrappers), offer the macro's parameters on unqualified names.
    void add_macro_params();

    /// Where a member declaration starts, as Sema offers its override
    /// declarations.
    void add_overrides();

    /// The names of other namespaces the prefix matches, with the qualifier
    /// they need, or with the `import` or the `#include` the file needs to
    /// reach them; after a qualifier naming a namespace, those of it the
    /// file does not reach yet, the name alone.
    void add_other_namespaces();

    /// SemaCodeComplete's `import name;` pattern skips implementation
    /// units, which import past their module declaration just the same.
    void add_import();

    /// The items: the declarations the list keeps rendered, the overloads
    /// of a name bundled, the items of one label deduplicated.
    auto finish() -> std::vector<Item>;

private:
    /// What the text after the name starts with.
    enum class Follows : std::uint8_t {
        Nothing,
        Parenthesis,
        Angle,
        Colon,
        /// After a constructor's `:`, a brace group the next initializer's
        /// `,` or the constructor's body follows: the initializer of the
        /// base or member named, not the body.
        BracedInitializer,
    };

    /// In `{ .` the fields rank in declaration order, the order C++
    /// designates them in: there those before the last one written
    /// cannot follow. A field designated as a whole cannot be again; one
    /// designated in part (`.inner.x = 1`) can (`.inner.y = 2`). Of several
    /// aggregates (Completing::aggregates), each one's fields rank after
    /// the previous one's, and each follows these rules in its own.
    struct Designators {
        llvm::StringMap<std::uint32_t> order;

        /// Of each aggregate, by its canonical declaration, the fields a
        /// designator may name next.
        llvm::DenseMap<const clang::Decl*, llvm::StringSet<>> may_follow;

        /// Of several aggregates, those each field may follow in.
        llvm::StringMap<std::string> classes;
    };

    /// An item, with what decides which of the items of its label stays
    /// (dedup_priority).
    struct Listed {
        protocol::CompletionItem item;
        int priority = 0;
        const clang::NamedDecl* documented = nullptr;
        bool best_deprecated = false;
        bool dot_to_arrow = false;
    };

    /// The overloads of one name, as the item of the first one stands for
    /// them.
    struct Bundle {
        protocol::CompletionItem item;
        float score = 0.0F;
        std::uint32_t count = 0;
        int priority = 0;
        std::string bundled_insert;
        bool bundled_snippet = false;
        const clang::NamedDecl* documented = nullptr;
        bool best_deprecated = false;
        bool dot_to_arrow = false;
    };

    /// A declaration matched, rendered once all are known if the list
    /// keeps it (code_completion.limit).
    struct Pending {
        clang::CodeCompletionResult candidate;
        Candidate item;
        float score;
    };

    Reply(Completing& completing,
          clang::CodeCompletionContext& context,
          Prefix prefix,
          CompletionEdit edit);

    bool member_access() const;

    /// Whether the completion names something unqualified, where the names
    /// of other namespaces can be offered with the qualifier they need. What
    /// the system headers declare ranks after the rest where it competes
    /// with it: not among the members of a class or a scope.
    bool unqualified() const;

    /// After a constructor's `:`, the one place Sema reports a symbol
    /// without a qualifier, it offers each base and member not initialized
    /// yet, bases first, each in declaration order, as a pattern of its
    /// name and the parameters of a constructor: a class with several comes
    /// once for each, and a member of a class type carries the class rather
    /// than itself.
    bool constructor_initializers() const;

    /// Whether the context expects a function itself rather than the result
    /// of calling it: a function pointer or reference, a member pointer.
    bool expects_function() const;

    /// Call or template arguments already written after the name: a `<`
    /// opens a template's, and compares anything else.
    bool arguments_follow(bool templated) const;

    bool allowed(llvm::StringRef keyword) const;

    /// After `t.`, `t->` or `T::` on a template parameter, Sema offers
    /// what the constraints on it require as patterns: a name and, for
    /// a call, the types of the arguments it is called with.
    bool offers_requirements() const;

    std::optional<float> match(llvm::StringRef filter);

    protocol::CompletionItem item_of(const Candidate& candidate,
                                     float score,
                                     std::string* folded_prefix = nullptr);

    void add_item(const Candidate& candidate);

    void add_pattern(const clang::CodeCompletionResult& candidate);

    void add_initializer(const clang::CodeCompletionResult& candidate, std::uint32_t order);

    void add_keyword_pattern(const clang::CodeCompletionString& pattern, unsigned priority);

    /// Sema offers an Objective-C method as a pattern where it is written
    /// whole: its declaration in an implementation, after the `-` or the
    /// return type, its body left to write; after a dot one taking no
    /// argument, read as a property; and in a message to `super` the
    /// method being written, passed its arguments — in place of the
    /// method's own candidate.
    void add_method_pattern(const clang::CodeCompletionString& pattern,
                            const clang::ObjCMethodDecl& method,
                            unsigned priority);

    void add_requirement(const clang::CodeCompletionString& pattern, unsigned priority);

    void add_macro(clang::CodeCompletionResult& candidate);

    bool left_out(const clang::CodeCompletionResult& candidate,
                  const clang::CXXRecordDecl* naming) const;

    /// `relevance` scales what the context makes of the candidate.
    void add_declaration(clang::CodeCompletionResult& candidate, float relevance);

    /// A declaration's item past its name: what costs most, its
    /// signature and types, spent on those the list keeps alone.
    void render(clang::CodeCompletionResult& candidate, Candidate item);

    /// What accepting a call inserts after the name, unless the
    /// arguments are written already or the name is not called here:
    /// its placeholders, or its parentheses with the cursor between them
    /// — what a bundle of several overloads takes too. A call without
    /// parameters is complete with its parentheses.
    void insert_call(Candidate& item, const clang::CodeCompletionString& ccs, bool called_here);

    /// Whether `decl` is, names, or a call of it returns, the type the
    /// context expects.
    bool expected(const clang::NamedDecl* decl) const;

    /// The declarations the list keeps: those of the best `limit` labels,
    /// a bundle of overloads one, as completion_list ranks them.
    void render_kept();

private:
    Completing& completing;

    clang::Sema& sema;

    clang::CodeCompletionContext& context;

    Prefix prefix;

    FuzzyMatcher matcher;

    /// What every item replaces, its text left to each.
    CompletionEdit edit;

    Follows follows;

    /// In a module unit, imports precede every other declaration of its
    /// purview, none in its global module fragment, and only an interface
    /// exports; elsewhere `export` only begins one, before any declaration.
    /// Clang's keywords know neither.
    bool imports;

    bool exports;

    Designators designators;

    std::vector<Listed> items;

    llvm::MapVector<std::string, Bundle, llvm::StringMap<unsigned>> bundles;

    std::vector<Pending> pending;

    /// The declarations offered, canonical: the names of other namespaces
    /// leave them out.
    llvm::DenseSet<const clang::Decl*> offered;

    llvm::StringSet<> plain_patterns;

    /// The selectors offered to declare: Sema offers one for every
    /// method declaring it, its overrides among them.
    llvm::StringSet<> declared_selectors;
};

}  // namespace clice::feature
