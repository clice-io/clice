module clice:compile.compilation;

import :compile.diagnostic;
import :compile.directive;
import :compile.include_cleaner;
import :compile.tokens;
import :support.prelude;
import :syntax.encoding_map;
import :syntax.header_context;
import :syntax.lexical_scan;
import :syntax.position;
import :syntax.source_text;
import :syntax.token;
import :vfs.file_system;
import :vfs.file_table;
import :vfs.path;

namespace clice {

namespace tidy {

/// The frozen clang-tidy configuration of one pass. Plain data on purpose:
/// it travels in worker requests and in a unit's compile request
/// (UnitRequest), both of which freeze it at takeoff.
struct TidyParams {
    /// Effective checks glob list in clang-tidy syntax; empty falls back
    /// to the built-in default set.
    std::string checks;

    /// Check options (the .clang-tidy CheckOptions map).
    std::vector<std::pair<std::string, std::string>> options;

    /// Checks whose findings report as errors (WarningsAsErrors globs).
    std::string warnings_as_errors;

    /// Also report findings in headers matching this regex (clang-tidy's
    /// HeaderFilterRegex; empty = focus file only).
    std::string header_filter;

    /// Headers excluded from reporting even when header_filter matches
    /// (clang-tidy's ExcludeHeaderFilterRegex).
    std::string exclude_header_filter;

    /// Also report findings in system headers.
    bool system_headers = false;

    /// What the checks take for headers and for sources by extension;
    /// unset keeps clang-tidy's defaults.
    std::optional<std::vector<std::string>> header_file_extensions;
    std::optional<std::vector<std::string>> implementation_file_extensions;

    /// Extra compiler args from the configuration. -W<group> flags are
    /// consumed engine-side by apply_warning_options so the Checks gate
    /// applies (the clangd approach, see clang_tidy.cpp); a batch lint run
    /// additionally applies the remaining args (command_extra_args) to
    /// its driver command at resolution, as clang-tidy itself does. The
    /// interactive command is never rewritten.
    std::vector<std::string> extra_args;
    std::vector<std::string> extra_args_before;

    /// The editor shape also runs the checks not known to be fast
    /// (tidy::slow_checks).
    bool slow_checks = false;

    /// Args a batch lint run takes out of its driver command
    /// (RemovedArgs), as it adds the extra args.
    std::vector<std::string> removed_args;

    /// The user the checks name (TODO comments): the configuration's, else
    /// this process's login name.
    std::optional<std::string> user;
};

class ClangTidyChecker;

}  // namespace tidy

enum class CompilationKind : std::uint8_t {
    /// Only preprocess the source file: directives are available, AST
    /// nodes are not.
    Preprocess,

    /// Build the preamble's PCH into output_file.
    Preamble,

    /// Build the PCH of the whole file into output_file: a precompiled
    /// header the build declares, which other files load.
    PrecompiledHeader,

    /// Build the PCM of a unit providing a module into output_file.
    ModuleInterface,

    /// Parse an open file, over a preamble PCH when one is given: the focus
    /// file's tokens and top-level declarations are collected for the
    /// features, the instantiations Sema made for the index, and clang-tidy
    /// runs in the editor shape.
    Content,

    /// Parse the whole translation unit for the index and lint: nothing is
    /// collected beyond directives, diagnostics and the instantiations Sema
    /// made, and clang-tidy runs in the batch shape.
    Whole,

    /// Run code completion at the point CompilationParams::completion
    /// names.
    Completion,
};

/// What a compile reads: its command, the files it is served from memory
/// and the precompiled files it loads. Copied when the same input compiles
/// again.
struct CompilationInput {
    /// The compile command.
    std::vector<std::string> arguments;

    /// The directory the command runs in.
    std::string directory;

    /// The project root: hashes that outlive the checkout's location
    /// name the unit's files relative to it (path::portable). Empty for
    /// none.
    std::string project_root;

    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> vfs = new vfs::View();

    /// The bytes of the files served from memory, by path.
    llvm::StringMap<std::string> buffers;

    /// The path the focus file's bytes are served by, as the open document
    /// holds them (add_focus); empty when the compile reads the file on disk or
    /// only a preamble's part of it.
    std::string focus;

    /// The suffix of a header context (add_synthesized). Clang's buffer of
    /// the focus file goes on with its include past the text add_focus
    /// serves.
    std::string suffix;

    /// The files add_synthesized served, by path, with what their text
    /// was cut from; see CompilationUnit::synthesized.
    llvm::StringMap<SynthesizedOrigin> synthesized;

    /// Synthesized files entered after the command's -includes by every
    /// compile but a preamble's (SynthesizedFile::Entry::Forced).
    std::vector<std::string> forced_includes;

    /// The PCH to load, and how much of the focus file's text it stands
    /// for: a preamble's, or with none a precompiled header the build
    /// declares, which a preamble's PCH built over it chains onto.
    std::pair<std::string, std::uint32_t> pch;

    /// The PCMs to load, by module name.
    llvm::StringMap<std::string> pcms;

    /// Serve the focus file's bytes from memory, as the open document holds
    /// them.
    void add_focus(llvm::StringRef path, llvm::StringRef bytes) {
        focus = path.str();
        add_remapped_file(path, bytes);
    }

    /// Serve a header context's synthesized files from memory.
    void add_synthesized(const SynthesizedFiles& files) {
        for(auto& file: files) {
            add_remapped_file(file.path, file.content);
            // Named as the unit names a file (CompilationUnit::entry_path),
            // the fragment and the file it was cut from alike.
            auto& origin = synthesized[CanonicalPath(Spelling::absolute(file.path)).str()];
            origin = file.origin;
            origin.source = CanonicalPath(Spelling::absolute(file.origin.source)).str();
            if(file.entry == SynthesizedFile::Entry::Forced) {
                forced_includes.push_back(file.path);
            }
        }
        suffix = suffix_path(files).str();
    }

    /// Serve `bytes` as the file at `path`, or the part of them before the
    /// place `bound` names in their text.
    void add_remapped_file(llvm::StringRef path, llvm::StringRef bytes, std::uint32_t bound = -1) {
        if(bound != -1) {
            bound += vfs::bom_length(bytes);
            assert(bound <= bytes.size());
            bytes = bytes.substr(0, bound);
        }
        buffers.try_emplace(path, bytes.str());
    }
};

class CompilationUnit;

/// What the rules of clice.toml say about the function bodies of the files
/// a compile reads (Rule::skip_function_body, index_function_body), in
/// declaration order: of the rules matching a file, the first to say
/// decides each.
struct FunctionBodyRules {
    struct Rule {
        /// Glob patterns over absolute paths, as compiled, matched against
        /// a file's names (RulePath::names); none matches every file.
        std::vector<std::string> patterns;

        std::optional<bool> skip;

        std::optional<bool> index;
    };

    std::vector<Rule> rules;
};

/// One compile: what it reads, which kind it is, and what else runs over
/// the parse.
struct CompilationParams {
    CompilationKind kind;

    CompilationInput input;

    /// Preamble, PrecompiledHeader and ModuleInterface: where the PCH or
    /// the PCM is written.
    std::string output_file;

    struct Completion {
        /// Where in the focus file.
        std::uint32_t offset = 0;

        /// Makes what clang hands the results to, for the unit once it has
        /// opened the focus file; the compile owns it.
        std::function<std::unique_ptr<clang::CodeCompleteConsumer>(CompilationUnit&)> consumer;
    };

    /// Completion: the point and its consumer.
    Completion completion;

    /// Run clang-tidy over the parse with this frozen configuration, in
    /// the shape the kind picks (see CompilationKind).
    std::optional<tidy::TidyParams> tidy;

    /// Preamble: the files loading the PCH are module units or import
    /// modules, so the PCH leaves preferred_name out, as clang leaves it out
    /// of the modules it writes (llvm/llvm-project#56490).
    /// clang bug: kept, a specialization the PCH declares after a module's
    /// (`basic_string_view<char>` of a global module fragment's
    /// <string_view>) has its type read through the attribute before it
    /// merges, and that type stays apart from the module's
    /// (clice-io/clice#1057 item 15).
    bool modular = false;

    /// Skip the bodies of the functions in the files the focus file's
    /// preamble enters (CompilationUnit::in_preamble), but those of
    /// templates likely to forward their arguments: the editor's compiles.
    /// Nothing in a skipped body is reported or instantiated, and so
    /// neither is a declaration being unused, which such a body may use. A
    /// completion skips every body but the one holding the point regardless.
    bool skip_bodies = false;

    /// Which files' function bodies every compile but their own skips, and
    /// which the index leaves out (CompilationUnit::skips_bodies,
    /// indexes_bodies).
    FunctionBodyRules function_bodies;

    /// A compile looking only for how the focus file's templates are
    /// instantiated: with `names`, it skips the focus file's function bodies
    /// as well, but those of templates and of a class's members, the one
    /// holding `point`, and those naming one of `names` or a template whose
    /// body does. Once calls past the point instantiate the template
    /// declared at `templated` `limit` times it skips every body, and stops
    /// after the declaration holding the last call.
    struct Instantiating {
        constexpr static std::uint32_t limit = 8;

        std::uint32_t point = 0;
        std::optional<llvm::StringSet<>> names;
        std::optional<std::uint32_t> templated;
    };

    std::optional<Instantiating> instantiating;

    /// Inactive regions of the consumed PCH's preamble share (flat
    /// begin/end offset pairs): the `#include`s there were never entered.
    std::vector<std::uint32_t> preamble_inactive_regions;

    /// Content: record focus-file includes, macro references and IWYU pragmas
    /// past the PCH for include-cleaner analysis, seeded with any
    /// `begin_keep` / `begin_exports` blocks left open at `preamble_bound`.
    /// Preamble and PrecompiledHeader builds always record their share.
    std::optional<include_cleaner::OpenBlocks> include_cleaner;

    /// Set to stop the compile, an old one a newer request replaces.
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);
};

/// Whether `word`, as `pp` has its macros, is a macro whose expansion
/// spells a word `wanted` takes, through the macros it expands in turn.
/// `read` keeps what each definition gave: a macro library's definitions
/// refer to each other many times over.
bool macro_spells(clang::Preprocessor& pp,
                  llvm::StringRef word,
                  llvm::function_ref<bool(llvm::StringRef)> wanted,
                  llvm::DenseMap<const clang::MacroInfo*, bool>& read);

enum class CompilationStatus : std::uint8_t {
    /// The parse ran to the end; the AST is usable, though diagnostics may
    /// hold errors.
    Completed,

    /// The compile was stopped; nothing in the unit is to be used.
    Cancelled,

    /// Clang never started parsing: an invalid command, an unknown target,
    /// an unreadable focus file, or a PCH or PCM rejected while loading.
    /// Diagnostics exist, mostly without a location; the AST does not.
    SetupFail,
};

/// A place in one of the files of a compile.
struct FileOffset {
    clang::FileID file;

    std::uint32_t offset = 0;

    friend bool operator==(const FileOffset&, const FileOffset&) = default;
};

/// Where a place in one of the files of a compile lies in the file it
/// stands for, named as CompilationUnit::file_path names it.
struct SourceOffset {
    llvm::StringRef path;

    std::uint32_t offset = 0;
};

/// Where a place lies for symbol-identity hashing: `source_of(position)`, with
/// the focus file's UTF-8 offset mapped back to its disk offset when the open
/// buffer is a transcoded view of a non-UTF-8 file (`mapped == false` when the
/// offset falls inside an opaque span or past the mapped prefix).
struct IdentityPlace {
    llvm::StringRef path;

    std::uint32_t offset = 0;

    bool mapped = true;
};

/// Where the user sees a name (CompilationUnit::seen_name).
struct SeenName {
    clang::SourceRange range;

    /// Its first token is written where it is seen: no macro body spells it.
    bool written = false;
};

/// One level of the macro expansions a token went through
/// (CompilationUnit::expansion_level).
struct ExpansionLevel {
    /// Where the token comes from at this level: the `#define` body, the
    /// macro argument, the scratch buffer of a `##` paste, or a location of
    /// a level further in when a macro produced it there.
    clang::SourceLocation spelling;

    /// Where the level was expanded: the macro's name where it is invoked;
    /// for an argument, its parameter's place in the body.
    clang::SourceLocation start;

    /// The level puts a macro argument in place of its parameter.
    bool argument = false;
};

/// A stretch of text in one of the files of a compile.
struct FileRange {
    clang::FileID file;

    LocalSourceRange range;
};

class FocusFile;

/// Run the compile `params` describes. The caller checks that the PCH and
/// the PCMs it hands in are still fresh.
std::unique_ptr<CompilationUnit> compile(CompilationParams params);

/// The AST of one compile, what clang reported while it ran, and the
/// helpers that read them.
class CompilationUnit {
public:
    CompilationUnit(const CompilationUnit&) = delete;
    CompilationUnit& operator=(const CompilationUnit&) = delete;

    ~CompilationUnit();

    /// What the compile was run for (CompilationParams::kind).
    auto kind() -> CompilationKind {
        return params.kind;
    }

    /// Whether the parse skipped function bodies (CompilationParams::skip_bodies).
    bool skips_bodies() {
        return params.skip_bodies;
    }

    /// Whether the parse ran to the end (CompilationStatus::Completed).
    bool completed() {
        return status == CompilationStatus::Completed;
    }

    /// Whether clang never started parsing (CompilationStatus::SetupFail).
    bool setup_fail() {
        return status == CompilationStatus::SetupFail;
    }

    /// Whether the compile was asked to stop (CompilationParams::stop),
    /// during the parse or since.
    bool stopped() {
        return params.stop->load(std::memory_order_relaxed);
    }

    /// The parse went on past a fatal error: clang reported nothing after
    /// it and instantiated no more templates, so the AST stops short. A
    /// PCH or PCM that turns out unreadable halfway through, or a module
    /// that fails to load, ends a parse this way.
    bool fatal_error();

    /// Preamble, PrecompiledHeader and ModuleInterface: whether clang
    /// produced the output file. It is written when the unit is destroyed.
    bool has_output();

    /// Get the file id for given file. If such file doesn't exist, the result
    /// will be invalid file id. If the the content of the file doesn't have
    /// `#pragma once` or guard macro, each inclusion of the file will generate
    /// a new file id, return the first one.
    auto file_id(clang::FileEntryRef file) -> clang::FileID;

    /// Same, for the file the compile's file manager finds at `file`;
    /// invalid when it finds none.
    auto file_id(llvm::StringRef file) -> clang::FileID;

    /// The file `location` is in; for a location a macro produced, the
    /// file of its expansion record.
    auto file_id(clang::SourceLocation location) -> clang::FileID;

    /// Where the token at `location` is written. Of `#define CALL(f) f(1) + 0`
    /// and `CALL(helper);`, `helper` is written in the argument and `(1)`
    /// in the `#define`; a token a `##` pasted, in the scratch buffer.
    auto written_at(clang::SourceLocation location) -> FileOffset;

    /// Where the user sees `location`: a macro argument where it is
    /// written, anything else a macro produced at the start of the
    /// invocation. Of the example above, `helper` in the argument, `(1)` at
    /// `CALL`.
    auto seen_at(clang::SourceLocation location) -> FileOffset;

    /// Where the macro invocation that produced `location` starts, the
    /// location itself outside macros: all of `helper(1) + 0` at `CALL`.
    auto produced_at(clang::SourceLocation location) -> FileOffset;

    /// The text `range` was written as, token for token: a macro argument
    /// its tokens, a whole expansion the invocation; none when the range
    /// takes in only part of a macro's own tokens (`helper(1)` above) or
    /// runs across files. In the focus file it is read off the tokens a Content
    /// compile collects, elsewhere off clang's own mapping.
    auto written_range(clang::SourceRange range) -> std::optional<FileRange>;

    /// Same, for a range of tokens or of characters, as a fix-it holds.
    auto written_range(clang::CharSourceRange range) -> std::optional<FileRange>;

    /// The text of the macro invocations that produced `range`, from the
    /// one its begin is in to the one its end is in; outside macros the
    /// range itself. Of the example above, all of `CALL(helper)` for
    /// `helper(1)` and for `helper` alike. A range running across files
    /// stops at the end of the first.
    auto produced_range(clang::SourceRange range) -> FileRange;

    /// Where the user sees the name the tokens of `name` spell: from where
    /// its first token is seen (seen_at) to its last, when both are written
    /// there, in that order, in one file; else at its first token alone, as
    /// when a macro body spells the name or a part of it.
    auto seen_name(clang::SourceRange name) -> SeenName;

    /// written_at as a location, which before() orders and the helpers
    /// above take.
    auto written_location(clang::SourceLocation location) -> clang::SourceLocation;

    /// seen_at as a location, likewise.
    auto seen_location(clang::SourceLocation location) -> clang::SourceLocation;

    /// Where the macro invocations that produced `range` begin and end, the
    /// range itself outside macros: produced_range's text as locations, its
    /// last token from where that token starts, for before() to order.
    auto produced_bounds(clang::SourceRange range) -> clang::SourceRange;

    /// Whether `a` comes before `b` in the translation unit: in the order
    /// clang read them, an included file's text at its include, a macro's
    /// expansion at its invocation in the order of its tokens.
    bool before(clang::SourceLocation a, clang::SourceLocation b);

    /// Whether `##` concatenated the token at `location`: it is written in the
    /// scratch buffer.
    bool concatenated(clang::SourceLocation location);

    /// The level of macro expansion `location`, a location a macro produced,
    /// comes out of. Walking `spelling` down reaches where the token is
    /// written (written_at); walking `start` up, where it is produced
    /// (produced_at).
    auto expansion_level(clang::SourceLocation location) -> ExpansionLevel;

    /// The file this compile serves.
    auto focus_file() -> FocusFile;

    /// The identity of the file entry (CanonicalPath), absolutized against
    /// the compile's working directory: symlinked spellings of a file
    /// resolve to one path, and so do hardlinked ones, which clang reads as
    /// one file: the path of the spelling it met first. A header context's
    /// fragment, which only memory holds, stands for the file its text was
    /// cut from. The result is guaranteed to be null-terminated.
    auto file_path(clang::FileEntryRef entry) -> llvm::StringRef;

    /// Same, for the file entry backing `fid`. The fid must be valid and
    /// backed by a file entry (asserted): synthetic buffers (<built-in>,
    /// <command line>, <scratch space>) have none — callers must filter
    /// them out first, see `is_builtin_file`.
    auto file_path(clang::FileID fid) -> llvm::StringRef;

    /// See CompilationInput::project_root.
    auto project_root() -> llvm::StringRef;

    /// The text of `fid` (see vfs::without_bom): the focus file's as the
    /// editor has it, any other's from the bytes clang read. Every offset the unit
    /// reports or takes is one in this text, though clang's buffer of a
    /// file keeps its byte order mark, and of the focus file holds a NUL at
    /// a completion's point and goes on with the include of a header
    /// context's suffix.
    auto file_content(clang::FileID fid) -> llvm::StringRef;

    /// The bytes of file_content(fid), its text, and what is derived from
    /// them.
    auto file_text(clang::FileID fid) -> SourceText&;

    /// The bytes this compilation read for `fid`, byte order mark included,
    /// or nullopt when it was never loaded here (e.g. a preamble header
    /// served from a PCH): never a fake buffer.
    auto loaded_file_bytes(clang::FileID fid) -> std::optional<llvm::StringRef>;

    /// The lines and columns of file_content(fid).
    auto positions(clang::FileID fid) -> PositionMap;

    /// The comments of file_content(fid).
    auto comments(clang::FileID fid) -> llvm::ArrayRef<LexicalInfo::Comment>;

    /// The lexical scan of file_content(fid).
    auto lexical(clang::FileID fid) -> const LexicalInfo&;

    /// Whether the file is one of the buffers clang makes up: the
    /// predefined macros with the command line's -D and -U (<built-in>),
    /// the tokens `##` pastes (<scratch space>).
    bool is_builtin_file(clang::FileID fid);

    /// Where `position` lies in the file it stands for: itself, but in a
    /// header context's fragment where the text the fragment copies lies in
    /// the file it was cut from. None in the text the context adds — its
    /// #line markers, the conditionals it balances, its includes of the
    /// next fragment. The end of a run of copied text maps too, so the ends
    /// of a range do.
    auto source_of(FileOffset position) -> std::optional<SourceOffset>;

    /// `source_of(position)` translated into disk-equivalent identity
    /// coordinates when the focus file carries an EncodingMap.
    auto identity_place(FileOffset position) -> std::optional<IdentityPlace>;

    /// Whether the location lies in a system header as the files including
    /// it see it: clang enters a header compiled as the focus file as the
    /// user's own, and it is a system header when the search directory of
    /// the command nearest above it is a system one.
    bool in_system_header(clang::SourceLocation location);

    /// Whether the location lies in a library the user does not edit, as
    /// clang marks it: in a header a system search directory found, or past
    /// a `#pragma GCC system_header` or a line marker's system flag. The
    /// focus file is the user's own otherwise, though its includers may see
    /// a system header (in_system_header).
    bool in_library(clang::SourceLocation location);

    /// Whether the file belongs to a borrowed includer context: synthesized
    /// itself, or entered through a synthesized file. Such files are the
    /// host's to index, not this unit's.
    bool from_context(clang::FileID fid);

    /// Whether the compile borrows an includer context: its focus file is
    /// a header, compiled as its host sees it.
    bool borrows_context();

    /// Whether the declaration opens before the focus file and closes past
    /// its start: the class, enumeration, namespace or function a fragment
    /// compiled in its includer's context sits inside.
    bool encloses_focus_file(const clang::Decl* decl);

    /// Whether the file is one the focus file's preamble enters, directly
    /// or not: one of the command's -includes, a header context's prefix
    /// among them, or a file the focus file includes before its preamble
    /// ends. A PCH build's focus file is a preamble whole. The part of a
    /// header context inside the braces the header sits in comes after the
    /// preamble.
    bool in_preamble(clang::FileID fid);

    /// Whether this compile skips the function bodies of `fid` as the rules
    /// say (CompilationParams::function_bodies); nullopt when none says, the
    /// compile's own choice standing. The focus file's bodies are its own
    /// compile's, unless the compile builds a precompiled header or a
    /// module's interface for the files reading it.
    std::optional<bool> skips_bodies(clang::FileID fid);

    /// Whether the index records what the function bodies at `location` use
    /// and what the instantiations of the templates there resolve: as the
    /// rules for its file say, else if it is the focus file — a library's
    /// text a preprocessed file holds included — or no library's
    /// (in_library). A file whose bodies the rules skip has none recorded.
    /// The file open in the editor (a Content compile's focus file) is
    /// recorded whole.
    bool indexes_bodies(clang::SourceLocation location);

    /// Where the file was entered: its `#include`; for the file a module
    /// was built from, the import that loaded the module. Invalid for the
    /// focus file and the buffers clang makes up.
    auto include_location(clang::FileID fid) -> clang::SourceLocation;

    /// Whether the file came in with a module an import loaded, a header
    /// unit or a named module, not with an `#include` or the PCH.
    bool imported(clang::FileID fid);

    /// The line and column `location` is produced at (produced_at), with
    /// the include its file was entered at; `#line` directives ignored.
    auto presumed_location(clang::SourceLocation location) -> clang::PresumedLoc;

    /// The location of `offset` in `fid`, an offset the unit reports (see
    /// file_content).
    auto create_location(clang::FileID fid, std::uint32_t offset) -> clang::SourceLocation;

    /// The length of the token where `location` is produced (produced_at):
    /// of a macro's expansion, the macro's name. Line splices are counted.
    auto token_length(clang::SourceLocation location) -> std::uint32_t;

    /// The text of the token written at `location` (written_at), with line
    /// splices and other physical-source escapes folded away. At a location
    /// in a file, `token_length` measures the physical span instead — the
    /// two differ exactly when the token needs such cleaning.
    auto token_spelling(clang::SourceLocation location) -> std::string;

    /// `token_spelling(token.getLocation())`, reconstructing the corresponding
    /// disk token spelling when the token lies in a transcoded focus file and
    /// overlaps an EncodingMap span.
    auto identity_spelling(const clang::Token& token) -> std::string;

    /// The token after the one at `location`, lexed raw, comments skipped:
    /// after where it is written, or after the invocation for the last
    /// token of a macro's expansion; none for any other token a macro
    /// produced, and an `eof` token past the end of the file.
    auto next_token(clang::SourceLocation location) -> std::optional<clang::Token>;

    /// The token before `location`, a location in a file, lexed raw,
    /// comments skipped; none at the start of the file.
    auto previous_token(clang::SourceLocation location) -> std::optional<clang::Token>;

    /// Whether this unit is a named module (interface or implementation).
    /// Must be checked before module_name(): the preprocessor asserts on
    /// name access for non-module units.
    bool is_named_module();

    /// The C++20 named module name, partition included.
    auto module_name() -> llvm::StringRef;

    /// Whether this unit's module declaration defines the name it declares:
    /// an interface unit's or a partition's, internal ones included. An
    /// implementation unit's (`module M;`) names a module defined elsewhere.
    bool defines_module();

    /// The definitions of the macro `name`, in the order the preprocessor
    /// met them: those of the preamble the compile loads too, which no
    /// directive of this compile records.
    auto macro_definitions(llvm::StringRef name) -> llvm::SmallVector<const clang::MacroInfo*>;

    /// The diagnostics the compile reported, each with its notes: the
    /// compiler's, and clang-tidy's findings in the editor shape. Those a
    /// suppression comment hides are left out, and a finding reported more
    /// than once is kept once.
    auto diagnostics() -> llvm::ArrayRef<Diagnostic>;

    /// The findings of a batch clang-tidy run, the compiler's diagnostics
    /// among them, as clang-tidy reports them but in the words diagnostics()
    /// gives them, each message's FileOffset one in its file's text
    /// (file_content); taken once.
    auto take_tidy_findings() -> std::vector<clang::tidy::ClangTidyError>;

    /// The top-level declarations the focus file writes or that enclose it
    /// (encloses_focus_file), in the order the parser finished them; a
    /// Content compile's global module fragment, which a PCH parsed, read
    /// back first.
    auto top_level_decls() -> llvm::ArrayRef<clang::Decl*>;

    /// The definitions the compile instantiated from templates, implicitly
    /// or for an explicit instantiation — function bodies, variable
    /// initializers and classes — in the order Sema finished them; empty
    /// for a preamble's and a completion's, which nothing indexes. A
    /// Content compile behind a preamble sees the function bodies the
    /// preamble left pending, not the classes it instantiated.
    auto instantiations() -> llvm::ArrayRef<const clang::Decl*>;

    /// When the compile started, by the system clock: a file changed after
    /// it may differ from what the compile read.
    chrono::milliseconds started_at();

    /// The dialect the compile parsed.
    clang::LangOptions& lang_options();

    /// The keywords of the compile's dialect, its own flags' included
    /// (`-fms-extensions`): the preprocessor's identifier table.
    auto keywords() -> const clang::IdentifierTable&;

    /// The AST, for what reads declarations and types; positions are the
    /// unit's own helpers'.
    clang::ASTContext& context();

    /// The semantic analysis that built the AST, for what asks it more.
    clang::Sema& sema();

    /// The preprocessor of the compile, for include-cleaner queries over
    /// header search and macro definitions.
    clang::Preprocessor& preprocessor();

    /// Whether this compile actually consumed a PCH (false when none was
    /// passed or a declared base PCH was refused and retried without it).
    bool used_pch() const {
        return !params.input.pch.first.empty();
    }

    /// Include-cleaner state captured during this compile; null when none
    /// was recorded or after `release_include_record()`.
    const include_cleaner::Record* include_record() const {
        return includes.get();
    }

    /// Drop the live include-cleaner record once analysis has run so a
    /// resident AST does not retain it.
    void release_include_record() {
        includes.reset();
    }

    /// The directives each file the preprocessor entered holds, by file:
    /// those of a preamble a PCH parsed left out.
    llvm::DenseMap<clang::FileID, Directive>& directives();

    /// The translation unit's declaration.
    clang::TranslationUnitDecl* tu();

    /// The external files this compilation read (include, `__has_include`,
    /// `#embed` and `__has_embed` targets, excluding the focus file itself
    /// and synthesized fragments), each with the hash of the bytes the
    /// compiler actually consumed, and the places its failed lookups looked
    /// (see absent), hash 0.
    std::vector<ReportedInput> deps();

    /// The places failed include and `__has_include` lookups looked that
    /// hold no file: creating one changes what this compilation would see.
    std::vector<std::string> absent();

    /// What a reader derives from the AST, such as the semantic map or the
    /// entity table: built as `T(unit)` on first use and kept until the
    /// unit is destroyed, then released before the AST.
    template <typename T>
    T& get() {
        for(auto& entry: derived) {
            if(entry.key == &derived_key<T>) {
                return static_cast<Derived<T>&>(*entry.data).value;
            }
        }
        // Building one may get another: store it only once it is built.
        auto data = std::make_unique<Derived<T>>(*this);
        auto& value = data->value;
        derived.push_back({&derived_key<T>, std::move(data)});
        return value;
    }

private:
    friend std::unique_ptr<CompilationUnit> compile(CompilationParams params);
    friend class FocusFile;

    class DiagnosticRecorder;
    class DirectiveRecorder;
    class ParseConsumer;
    class ParseAction;

    explicit CompilationUnit(CompilationParams params);

    /// The consumer filling collected_diagnostics, see diagnostic.cpp.
    std::unique_ptr<clang::DiagnosticConsumer> diagnostic_recorder();

    /// The callbacks filling collected_directives and absent_paths, see
    /// directive.cpp.
    std::unique_ptr<clang::PPCallbacks> directive_recorder();

    auto SM() -> clang::SourceManager& {
        return instance->getSourceManager();
    }

    /// The length of the byte order mark clang's buffer of `fid` starts
    /// with, which its text leaves out (file_content).
    auto bom_length(clang::FileID fid) -> std::uint32_t;

    /// Where the file location `location` lies (see file_content), the
    /// PCH's copy of the focus file being the focus file.
    auto decompose(clang::SourceLocation location) -> FileOffset;

    /// decompose() of the place clang names by its offset `offset` in the
    /// buffer of `fid`, as clang-tidy reports one.
    auto decompose(clang::FileID fid, std::uint32_t offset) -> FileOffset;

    /// The parser splits a `>>` closing two template argument lists in two:
    /// the first `>` becomes a macro location over its half of the token.
    auto split_half(clang::SourceLocation location) -> std::optional<FileRange>;

    /// The path of the file entry itself (see file_path), a fragment's
    /// own.
    auto entry_path(clang::FileEntryRef entry) -> llvm::StringRef;

    /// What the function body rules say of a file.
    struct BodyRule {
        std::optional<bool> skip;

        std::optional<bool> index;
    };

    /// What the function body rules say of `fid`: of the rules matching
    /// it, the first to say decides each.
    auto body_rule(clang::FileID fid) -> const BodyRule&;

    /// What the synthesized file was cut from; null for any other.
    const SynthesizedOrigin* origin(clang::FileEntryRef entry);

    const SynthesizedOrigin* origin(clang::FileID fid);

    const EncodingMap* focus_encoding_map();

    /// Whether the request synthesized the file (a header context's
    /// fragment, see CompilationInput::add_synthesized): no file on disk
    /// carries its bytes, so nothing may depend on it.
    bool synthesized(clang::FileID fid);

    /// Create the `clang::CompilerInvocation` of the compile: the command,
    /// with every flag clice needs set and every one it must not see reset.
    std::unique_ptr<clang::CompilerInvocation>
        create_invocation(clang::DiagnosticConsumer* consumer);

    CompilationStatus run();

    /// Must be called before EndSourceFile because the ast context can be
    /// destroyed later.
    void run_tidy();

    struct DerivedBase {
        virtual ~DerivedBase() = default;
    };

    template <typename T>
    struct Derived : DerivedBase {
        explicit Derived(CompilationUnit& unit) : value(unit) {}

        T value;
    };

    struct DerivedEntry {
        const void* key;

        std::unique_ptr<DerivedBase> data;
    };

    /// One per type, its address the type's key in `derived`. Not const:
    /// the linker may fold equal constants into one address.
    template <typename T>
    inline static char derived_key = 0;

    CompilationParams params;

    CompilationStatus status = CompilationStatus::SetupFail;

    /// See fatal_error.
    bool fatal = false;

    /// See has_output.
    bool output_ready = false;

    /// Preamble and PrecompiledHeader: whether the PCH instantiates the
    /// templates its code uses; compile() clears it to build again when
    /// that raised an error.
    bool instantiate = true;

    /// Preamble and PrecompiledHeader: how many errors clang had raised
    /// when the parse reached the end of the focus file.
    std::optional<unsigned> errors_at_end;

    /// When the compile started.
    chrono::milliseconds build_time;

    /// Every place a failed include or `__has_include` lookup looked, see
    /// CompilationUnit::absent.
    llvm::StringSet<> absent_paths;

    /// Memo of CompilationUnit::origin, by file.
    llvm::DenseMap<clang::FileID, const SynthesizedOrigin*> origins;

    /// Memo of CompilationUnit::from_context.
    llvm::DenseMap<clang::FileID, bool> context_files;

    /// Memo of CompilationUnit::in_system_header for the focus file.
    std::optional<bool> focus_in_system_directory;

    /// Memo of CompilationUnit::in_preamble.
    llvm::DenseMap<clang::FileID, bool> preamble_files;

    /// Memo of CompilationUnit::bom_length.
    llvm::DenseMap<clang::FileID, std::uint32_t> bom_lengths;

    /// Memo of CompilationUnit::body_rule.
    llvm::DenseMap<clang::FileID, BodyRule> body_rules;

    /// The function body rules' patterns, compiled on first use.
    std::optional<std::vector<std::vector<kotatsu::GlobPattern>>> body_globs;

    /// Where the focus file's preamble ends (in_preamble), found on first
    /// use.
    std::optional<std::uint32_t> preamble_end;

    /// The FileID of each file, as DirectiveRecorder saw the unit first
    /// enter it or SourceManager::translateFile found it: translateFile
    /// scans every SLocEntry, loading a precompiled header's, and a guarded
    /// header asks for it again on each include it skips.
    llvm::DenseMap<const clang::FileEntry*, clang::FileID> file_ids;

    /// The buffers clang reads params.input.buffers through; clang leaves
    /// them to their owner (RetainRemappedFileBuffers).
    std::vector<std::unique_ptr<llvm::MemoryBuffer>> remapped_buffers;

    /// The frontend action used to build the unit.
    std::unique_ptr<clang::FrontendAction> action;

    /// Compiler instance, responsible for performing the actual compilation and managing the
    /// lifecycle of all objects during the compilation process.
    std::unique_ptr<clang::CompilerInstance> instance;

    /// See get, in the order they were built.
    llvm::SmallVector<DerivedEntry, 4> derived;

    /// The tokens a Content compile collects for the features.
    std::optional<TokenMap> collected_tokens;

    /// All directive information collected during the preprocessing.
    llvm::DenseMap<clang::FileID, Directive> collected_directives;

    /// Each file entry's own path (entry_path), made on first use.
    llvm::DenseMap<clang::FileEntryRef, llvm::StringRef> path_cache;

    /// Each file's text (file_content), made on first use.
    llvm::DenseMap<clang::FileID, std::unique_ptr<SourceText>> texts;

    llvm::BumpPtrAllocator path_storage;

    std::vector<Diagnostic> collected_diagnostics;

    /// The compiler's messages clice words otherwise in collected_diagnostics,
    /// as clang formats them, each with clice's words.
    llvm::StringMap<std::string> reworded;

    std::vector<clang::Decl*> collected_decls;

    std::vector<const clang::Decl*> collected_instantiations;

    std::unique_ptr<tidy::ClangTidyChecker> checker;

    std::unique_ptr<include_cleaner::Record> includes;

    bool encoding_checked = false;

    std::optional<EncodingMap> encoding_map;
};

/// The file a compile serves: the one the user opened, a header compiled
/// in its host's context too. The preamble a consumed PCH holds is part of
/// it, at the same offsets.
class FocusFile {
public:
    explicit FocusFile(CompilationUnit& unit) : unit(unit) {}

    /// The file's id, which the positions the unit reports in it carry.
    auto file() -> clang::FileID;

    /// Whether `fid` is this file or the preamble of it a consumed PCH
    /// recorded, where the preamble's directives point.
    bool contains(clang::FileID fid);

    /// Whether the user sees `location` (seen_at) in the part of this file
    /// a consumed PCH parsed: the tokens a compile collects hold none of
    /// it.
    bool parsed_by_pch(clang::SourceLocation location);

    /// The text itself, for what reads a SourceText whole.
    auto text() -> SourceText&;

    /// CompilationUnit::file_content of this file.
    auto content() -> llvm::StringRef;

    /// CompilationUnit::positions of this file.
    auto positions() -> PositionMap;

    /// The tokens a Content compile collects, the only kind that collects
    /// them.
    auto tokens() -> const TokenMap&;

    /// The lexical scan of the text, run on first use: the one every
    /// feature reads its raw tokens, comments and directive lines from.
    auto lexical() -> const LexicalInfo&;

    /// What `token`, one of lexical()'s, lexes as (SourceText::kind).
    auto kind(const Token& token) -> TokenKind;

    /// The location at `offset`.
    auto location(std::uint32_t offset) -> clang::SourceLocation;

    /// CompilationUnit::seen_at, when it is in this file.
    auto offset(clang::SourceLocation location) -> std::optional<std::uint32_t>;

    /// CompilationUnit::written_at, when it is in this file.
    auto written_offset(clang::SourceLocation location) -> std::optional<std::uint32_t>;

    /// Where the macros this file defines are invoked to produce tokens, as
    /// locations, each once, in the order of the translation unit: at the
    /// start of the text that invokes one, produced as produced_at says — an
    /// invocation a macro's body writes at that macro's invocation, one
    /// written in a macro's argument where it stands in the argument. One
    /// expanding to nothing leaves clang no record of it.
    auto macro_invocations() -> std::vector<clang::SourceLocation>;

    /// CompilationUnit::written_range, when it is in this file.
    auto written_range(clang::SourceRange range) -> std::optional<LocalSourceRange>;

    /// CompilationUnit::produced_range, when it is in this file.
    auto produced_range(clang::SourceRange range) -> std::optional<LocalSourceRange>;

private:
    CompilationUnit& unit;
};

/// How compile() builds a PCH: its inputs are checked by size alone when
/// it is loaded, the templates its preamble uses are instantiated in it
/// unless that raises an error, template bodies are deferred only when the
/// command asks, function bodies are skipped under skip_bodies, preferred
/// names are left out under modular, an expansion of its own ends it, and
/// -Wempty-translation-unit is suppressed in preamble builds. Keys of cached
/// PCHs include it, so a blob built under another rule is never reused.
constexpr llvm::StringRef pch_build_rule(bool skip_bodies, bool modular) {
    if(modular) {
        return skip_bodies ? "size,instantiated,undeferred,ended,no_empty_tu,skipped,modular"
                           : "size,instantiated,undeferred,ended,no_empty_tu,modular";
    }
    return skip_bodies ? "size,instantiated,undeferred,ended,no_empty_tu,skipped"
                       : "size,instantiated,undeferred,ended,no_empty_tu";
}

/// The warnings that a declaration is unused: a use in a body skip_bodies
/// skipped goes unseen, so a compile under it raises them for the
/// declarations only such a body uses too.
constexpr inline std::array<unsigned, 6> unused_declaration_warnings = {
    clang::diag::warn_unused_function,
    clang::diag::warn_unused_member_function,
    clang::diag::warn_unused_template,
    clang::diag::warn_unneeded_internal_decl,
    clang::diag::warn_unneeded_static_internal_decl,
    clang::diag::warn_unneeded_member_function,
};

/// Whether `diagnostic` is an error the compilation reports: one of error
/// level, but for the unused declarations a compile skipping bodies raises,
/// which -Werror may have made errors.
bool reported_error(CompilationUnit& unit, const Diagnostic& diagnostic);

/// The messages of a finished compilation's reported errors, in the order
/// clang raised them.
std::vector<std::string> collect_errors(CompilationUnit& unit);

}  // namespace clice
