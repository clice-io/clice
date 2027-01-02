module clice:feature.code_completion;

import :command.search_config;
import :compile.compilation;
import :feature.code_completion.cursor;
import :feature.documentation;
import :index.query.reach;
import :index.query;
import :support.json;
import :support.prelude;
import :syntax.dependency_graph;
import :syntax.lexer;
import :syntax.position;
import :syntax.include_pragmas;
import :syntax.include_resolver;
import :syntax.scan;
import :syntax.source_text;
import :vfs.dir_cache;
import :vfs.file_table;
import :vfs.ids;
import :vfs.path;

namespace clice::feature {

/// What completing a call or a template inserts after the name
/// (CodeCompletionOptions::arguments).
enum class CompletionArguments : std::uint8_t {
    Placeholders,
    Delimiters,
    None,
};

/// Corresponds to the `[code_completion]` section in clice.toml.
KANNOTATE_TYPE(struct CodeCompletionOptions, presence_all = optional);
struct CodeCompletionOptions {
    KANNOTATE(&arguments,
              with = type<LowercaseNames>,
              description =
                  "What completing a call or a template inserts after the "
                  "name: \"placeholders\" its parentheses or angle brackets "
                  "with a placeholder per parameter, \"delimiters\" the empty "
                  "parentheses or brackets with the cursor between them, "
                  "\"none\" the name alone. It applies to functions, "
                  "function-like macros, variables holding a lambda and "
                  "class, alias and variable templates; an overload set "
                  "listed as one item takes the delimiters. Nothing is "
                  "added where the arguments are written already or the "
                  "name is not called, as when taking a function's "
                  "address. Clients without snippet support get the "
                  "parentheses of a call alone. An Objective-C message "
                  "takes a placeholder or an empty tab stop after each piece "
                  "of its selector, its first piece alone with \"none\" or "
                  "without snippet support.")
    CompletionArguments arguments = CompletionArguments::Placeholders;

    KANNOTATE(&bundle_overloads,
              description = "Collapse an overload set into a single completion item.")
    bool bundle_overloads = true;

    KANNOTATE(&statement_snippets,
              description =
                  "Complete statements such as `if` and `for` as snippets "
                  "with placeholders for their parts; otherwise only the "
                  "keyword is inserted. Ignored for clients without "
                  "snippet support.")
    bool statement_snippets = false;

    KANNOTATE(&dot_to_arrow,
              description =
                  "After `.` on a pointer, list the members `->` reaches and "
                  "turn the `.` into `->` when one is chosen.")
    bool dot_to_arrow = true;

    KANNOTATE(&all_scopes,
              description =
                  "Where an unqualified name is being typed, also offer "
                  "the project's names of other namespaces it matches, "
                  "inserting the qualifier they need; one in several "
                  "namespaces is offered once per namespace. Names the "
                  "file reaches already are offered as they are; for the "
                  "others see `insert_includes` and `insert_imports`. "
                  "The names of other namespaces come from the index.")
    bool all_scopes = true;

    KANNOTATE(&insert_includes,
              description =
                  "With `all_scopes`, also offer names declared, and macros "
                  "defined, in headers the file does not include yet, adding "
                  "the `#include` of the header that holds them.")
    bool insert_includes = true;

    KANNOTATE(&angled_includes,
              description =
                  "Glob patterns of the headers whose `#include`, added by "
                  "completion or a code action, takes angle brackets, "
                  "matched against the path written between them "
                  "(`fmt/core.h`) with the syntax of a rule's `patterns`: "
                  "`fmt/**` matches every header below `fmt/`. A header "
                  "neither this nor `quoted_includes` matches takes quotes "
                  "when found next to the file or through `-iquote` or "
                  "`-I`, and angle brackets when found through `-isystem`, "
                  "`-idirafter` or a framework directory; one an IWYU "
                  "pragma names to include instead keeps the pragma's. A "
                  "header found through the toolchain's own directories, "
                  "the standard library's, always takes angle brackets. A "
                  "pattern is followed even where its delimiters do not "
                  "find the header: angle brackets do not search the "
                  "file's own directory or `-iquote`.")
    std::vector<std::string> angled_includes;

    KANNOTATE(&quoted_includes,
              description =
                  "Glob patterns of the headers whose `#include`, added by "
                  "completion or a code action, takes quotes, as "
                  "`angled_includes` describes. A header both match takes "
                  R"(quotes: `angled_includes = ["**"]` with )"
                  R"(`quoted_includes = ["myproj/**"]` gives every header )"
                  "angle brackets but the project's own.")
    std::vector<std::string> quoted_includes;

    KANNOTATE(&insert_imports,
              description =
                  "With `all_scopes`, also offer names exported by modules "
                  "the file does not import yet, adding the `import`. A file "
                  "that imports modules or is a module unit takes a header's "
                  "name a module exports — by an exported using-declaration "
                  "in the name's own namespace, or as an exported "
                  "declaration of a header its interface includes — with the "
                  "`import` of the module nearest it rather than the header, "
                  "but in that module's own units, and, where the project "
                  "builds the `std` module, the "
                  "standard library's names with `import std;`. Without it, "
                  "those names take their header's `#include`, with "
                  "`insert_includes`.")
    bool insert_imports = true;

    KANNOTATE(&limit,
              description =
                  "Maximum number of completion items, the best ranked, "
                  "or `\"unlimited\"`. A list cut short is marked "
                  "incomplete, so the editor asks again as you type.")
    Limit limit = 100u;
};

/// What the editor's completion supports, read once from the LSP
/// capabilities it sends at the handshake (`completionItem.snippetSupport`,
/// `insertReplaceSupport`, `documentationFormat`), whose nested optionals
/// the completion and the worker computing it need not read again.
struct CompletionClient {
    /// Insert texts may carry placeholders.
    bool snippets = false;

    /// An item may carry both an insert and a replace range; the editor
    /// picks one by its own setting.
    bool insert_replace = false;

    /// Documentation may be markdown rather than plain text.
    bool markdown = false;
};

/// A name completion may offer from the project's index: the completion
/// looks it up to tell whether the file reaches
/// it already, and offers one it does not reach with the qualifier, the
/// include or the import that does (CodeCompletionOptions::all_scopes).
struct ScopeCandidate {
    std::string name;

    /// The namespaces around it, outermost first, inline ones left out;
    /// an enumerator's enumeration last.
    std::vector<std::string> scope;

    protocol::CompletionItemKind kind = protocol::CompletionItemKind::Text;

    /// A macro, named in no namespace and declaring nothing.
    bool macro = false;

    bool is_template = false;
    bool deprecated = false;

    /// The module an import of which reaches it: the one declaring it, one
    /// exporting what a header declares, the project's `std` for a name of
    /// the standard library.
    index::ModuleReach reach;

    /// The symbol, by which the server picks the header declaring it.
    std::uint64_t symbol = 0;
};

/// Where an `#include` a completion item needs goes.
struct IncludePlace {
    protocol::Position position;

    /// A module unit without a global module fragment opens one there.
    bool opens_fragment = false;

    /// The file is C: a standard name's header is the C library's.
    bool c = false;
};

/// A completion's reply before the server finishes it: an item whose
/// `data` holds a symbol (ScopeCandidate::symbol) names what the file does
/// not include yet, and is whole once it adds the `#include` of the header
/// declaring it, at `include`. With such items the list is not cut to
/// `code_completion.limit` yet: one whose header is unknown goes first.
struct Completion {
    protocol::CompletionList list;
    std::optional<IncludePlace> include;
};

/// What a compile of the code completes with (code_complete): the names of
/// other scopes the index offers for the name typed (ScopeCandidate), and
/// whether it holds more of them.
struct CompileCompletion {
    std::vector<ScopeCandidate> candidates;
    bool more_candidates = false;

    /// The file's resolved raw lexer dialect, forwarded from the server or
    /// inspect driver so completion workers need not re-parse compile flags.
    DialectKey dialect;
};

/// The completion at the point of `params`. Of the files the compile loads,
/// Sema reads the names the typed one matches where it lists names
/// (TypedNames), and all of them where nothing is typed yet.
auto code_complete(CompilationParams params,
                   const CodeCompletionOptions& options,
                   const DocumentationOptions& documentation,
                   const CompletionClient& client,
                   PositionEncoding encoding = PositionEncoding::UTF16,
                   const CompileCompletion& names = {}) -> Completion;

/// The most names one completion takes from the index (ScopeCandidate), and
/// reads of the files its compile loads where a name is typed (TypedNames).
constexpr inline std::size_t scope_candidate_limit = 100;

/// The delimiters the user includes some headers with
/// (`code_completion.quoted_includes` and `angled_includes`), compiled:
/// glob patterns matching the path written between them.
struct IncludeDelimiters {
    std::vector<kotatsu::GlobPattern> quoted;
    std::vector<kotatsu::GlobPattern> angled;

    /// Whether an include of `path` (`fmt/core.h`) takes angle brackets:
    /// none when no pattern matches it, quotes when both lists do.
    std::optional<bool> angled_for(llvm::StringRef path) const;
};

/// The argument, quotes or brackets included, of an `#include` of `header`
/// in the file `names` names headers for: angle brackets for one of the
/// toolchain's own headers, else the delimiters `delimiters` asks for, else
/// those of the directories finding it (IncludeName::Found). None where no
/// include names it.
std::optional<std::string> include_argument(IncludeNames& names,
                                            const IncludeDelimiters& delimiters,
                                            CanonicalRef header,
                                            bool exclude_toolchain = false);

/// The arguments of the `#include`s bringing headers into `file`, IWYU
/// pragmas followed: the header a private one's pragma names to include
/// instead, or a header including it that exports it, brought the same way
/// in turn; the header's own (include_argument) else. Each header's pragmas
/// are read from the disk once.
class IncludeArguments {
public:
    IncludeArguments(const FileTable& files,
                     const DependencyGraph& graph,
                     Fid file,
                     const SearchConfig& search,
                     vfs::Scope& scope,
                     const IncludeDelimiters& delimiters);

    /// None where no include brings it: in the file itself, a context
    /// header, a private header nothing exports, or a toolchain header when
    /// `exclude_toolchain` is set.
    std::optional<std::string> of(Fid header, bool exclude_toolchain = false);

private:
    std::optional<std::string> follow(Fid header,
                                      bool exclude_toolchain,
                                      llvm::SmallVectorImpl<Fid>& visited);

    const IncludePragmas& pragmas_of(Fid header);

private:
    const FileTable& files;

    const DependencyGraph& graph;

    Fid file;

    IncludeNames names;

    const IncludeDelimiters& delimiters;

    llvm::DenseMap<Fid, IncludePragmas> pragmas;
};

/// A completion's reply finished (Completion): an item naming what the
/// file does not include yet takes the `#include` of the header declaring
/// it, at `include`, with the delimiters `delimiters` asks for; one whose
/// header is unknown goes. The list is then cut to `limit`.
auto finish_completion(protocol::CompletionList list,
                       const IncludePlace& include,
                       llvm::ArrayRef<ScopeCandidate> candidates,
                       const index::IndexQuery& query,
                       const DependencyGraph& graph,
                       Fid file,
                       const SearchConfig& search,
                       const IncludeDelimiters& delimiters,
                       std::uint32_t limit) -> protocol::CompletionList;

/// The buffer of an open translation unit, which may declare another module
/// than the graph knows until the file is saved, or one where the graph
/// knows none.
struct OpenUnit {
    Fid file;
    llvm::StringRef text;
};

/// A completion request as the server has it before any compile.
struct CompletionInputs {
    /// The file completed in and its text, read in the file's dialect.
    Fid file;
    SourceText& source;

    /// The request, its positions in `encoding`, the one the client and the
    /// server agreed on.
    const protocol::CompletionParams& params;
    PositionEncoding encoding;

    const CodeCompletionOptions& options;
    const CompletionClient& client;

    /// The project: the dependency graph names the modules.
    const DependencyGraph& graph;

    /// The header search of the file's command, asked only where an
    /// include path is completed.
    llvm::function_ref<SearchConfig()> search;

    /// The module declaration of the text given, read by the preprocessor
    /// under the file's command: asked where an import is completed below
    /// a declaration a conditional holds.
    llvm::function_ref<ScanResult(llvm::StringRef)> declared_module;

    /// The buffers of the project's other open translation units, asked
    /// where a module name is completed.
    llvm::function_ref<std::vector<OpenUnit>()> open_units;

    /// Standard library modules (`std`, `std.compat`) offered by this file's
    /// toolchain for `import` completion, as `(logical_name, source_file)`.
    llvm::function_ref<llvm::SmallVector<std::pair<std::string, Fid>, 2>()> std_modules;

    /// The project's index: the names it offers a compile, the
    /// documentation of the modules a module name completes with.
    const index::IndexQuery& query;
    const DocumentationOptions& documentation;
};

/// A trigger character opened nothing to complete: the client gets no
/// items.
struct NoCompletion {};

/// The completion at a point, as far as the server answers it alone. A
/// client without request-side gating (nvim, zed) forwards every keystroke
/// of an advertised trigger character: space is advertised only so that
/// `import ` opens module suggestions, `#` for directive names, the others
/// for include paths and member or scope access, and any other use of them
/// completes nothing. A directive name, an include path and a module name
/// are completed here; other code by a compile, given the index's names for
/// the name typed: those the file reaches, and those it reaches once it
/// includes or imports what declares them.
auto code_complete(const CompletionInputs& inputs)
    -> std::variant<NoCompletion, protocol::CompletionList, CompileCompletion>;

/// The directives a directive name being typed (`completing`) may name,
/// as a compile's completion offers them: `#elif`, `#else` and `#endif`
/// inside a conditional block (CompletionName::conditional). A directive's
/// arguments come as placeholders with statement snippets.
auto directive_completion(const CompletionName& completing,
                          const PositionMap& map,
                          PositionEncoding encoding,
                          const clang::LangOptions& dialect,
                          const CodeCompletionOptions& options,
                          const CompletionClient& client) -> protocol::CompletionList;

/// The paths an `#include` being typed (`completing`) may go on with in
/// `text`, the file at `path`, as `search` finds them: a directory leaves
/// the path open for the `/` typed next, a header closes the directive.
/// An item clice takes for a header has the `data` `"header"`.
auto include_completion(const CompletionName& completing,
                        llvm::StringRef text,
                        const PositionMap& map,
                        PositionEncoding encoding,
                        llvm::StringRef path,
                        const SearchConfig& search,
                        vfs::Scope& scope,
                        std::uint32_t limit) -> protocol::CompletionList;

/// The modules an `import` or a module declaration being typed
/// (`completing`) may name, each with its documentation: the better the
/// name typed matches, the earlier; then the unit's own partitions first,
/// then the modules whose interface lies nearest the file — the fewest
/// directories up from it to one holding the interface.
/// The other open units provide what their buffers declare, the file what
/// its text does.
auto module_completion(const CompletionName& completing, const CompletionInputs& inputs)
    -> protocol::CompletionList;

/// Completion items rank alike wherever they come from: a compile's
/// candidates, the directives, the include paths and the module names.
///
/// How strongly the context asks for a candidate, apart from how its name
/// matches: clang's priority — locals before members before the rest, a
/// type the context expects ahead of all, macros last — as a factor around
/// 1, the priority of a keyword.
inline float priority_weight(unsigned priority) {
    return std::max(0.05F, (90.0F - static_cast<float>(priority)) / 50.0F);
}

/// Ascending sort text for a candidate scoring `score`, at most 8; `order`
/// breaks ties.
inline std::string sort_text(float score, std::optional<std::uint32_t> order) {
    auto text = std::format("{:.4f}", 8.0F - score);
    if(order) {
        text += std::format("{:05}", *order);
    }
    return text;
}

/// The reply listing `items` under `code_completion.limit`: the best ranked
/// stay, ties by label, and a list cut short is marked incomplete.
inline auto completion_list(std::vector<protocol::CompletionItem> items, std::uint32_t limit)
    -> protocol::CompletionList {
    protocol::CompletionList list{.is_incomplete = false, .items = std::move(items)};
    if(list.items.size() > limit) {
        ranges::sort(list.items, {}, [](const protocol::CompletionItem& item) {
            return std::tie(static_cast<const std::optional<std::string>&>(item.sort_text),
                            item.label);
        });
        list.items.resize(limit);
        list.is_incomplete = true;
    }
    return list;
}

/// Text a snippet takes literally: `$` and `\` would otherwise start or
/// escape a snippet construct, and inside a placeholder `}` would end it.
inline auto escape_snippet(llvm::StringRef text, bool placeholder = false) -> std::string {
    std::string escaped;
    for(char c: text) {
        if(c == '$' || c == '\\' || (placeholder && c == '}')) {
            escaped += '\\';
        }
        escaped += c;
    }
    return escaped;
}

}  // namespace clice::feature
