module;

#include "clang-tidy/ClangTidyForceLinker.h"

module clice;

import :compile.diagnostic;
import :compile.tidy;
import :support.logging;
import :syntax.lexical_scan;
import :vfs.file_system;
import :vfs.path;

namespace clice::tidy {

using namespace clang::tidy;

namespace {

bool in_focus_file(clang::SourceLocation loc, const clang::SourceManager& sm) {
    if(!loc.isValid()) {
        return false;
    }
    clang::FileID fid = sm.getFileID(sm.getExpansionLoc(loc));
    return fid == sm.getMainFileID() || fid == sm.getPreambleFileID();
}

/// The #include and #define directives of the focus file's preamble,
/// replayed to the tidy checks' callbacks: a compile against a PCH never
/// preprocesses them. Include-aware checks look for them, and a fix
/// inserting an include places it among them, or leaves out one the file
/// already has; macro checks look at the names defined. clangd's
/// ReplayPreamble, read from the source: the preamble's inactive regions
/// tell the directives the PCH never entered, and one naming its file
/// through a macro has no filename to replay. Conditionals are not
/// replayed.
class PreambleReplay : public clang::PPCallbacks {
public:
    PreambleReplay(CompilationUnit& unit,
                   clang::Preprocessor& pp,
                   clang::PPCallbacks& delegate,
                   std::uint32_t bound,
                   llvm::ArrayRef<std::uint32_t> inactive) :
        unit(unit), pp(pp), delegate(delegate), bound(bound), inactive(inactive) {}

    /// The preamble's includes follow the predefines buffer, the last
    /// thing the compile enters before the focus file's rest; replayed once
    /// every callback has left it, so they arrive in the focus file's scope.
    void LexedFileChanged(clang::FileID,
                          LexedFileChangeReason reason,
                          clang::SrcMgr::CharacteristicKind,
                          clang::FileID prev,
                          clang::SourceLocation) override {
        if(reason == LexedFileChangeReason::ExitFile &&
           pp.getSourceManager().getBufferOrFake(prev).getBufferIdentifier() == "<built-in>") {
            replay();
        }
    }

private:
    void replay() {
        using Kind = LexicalInfo::Directive::Kind;
        auto text = unit.file_content(pp.getSourceManager().getMainFileID());
        // A prefix is lexed off a copy: the lexer reads up to a NUL
        // terminator, which a prefix lacks.
        auto lexical = lexical_scan(text.take_front(bound).str(), pp.getLangOpts());
        for(auto& directive: lexical.directives) {
            if(in_inactive(directive.range.begin) ||
               (directive.kind != Kind::Include && directive.kind != Kind::Define)) {
                continue;
            }
            auto words = lexical.words(directive);
            if(words.size() < 2) {
                continue;
            }
            if(directive.kind == Kind::Include) {
                replay_include(directive, words[0], words[1], text);
            } else if(words[1].is_identifier()) {
                replay_define(token_of(words[1], text));
            }
        }
    }

    bool in_inactive(std::uint32_t offset) const {
        for(std::size_t i = 0; i + 1 < inactive.size(); i += 2) {
            if(inactive[i] <= offset && offset < inactive[i + 1]) {
                return true;
            }
        }
        return false;
    }

    /// The focus file's raw identifier `token` as the preprocessor sees it,
    /// its identifier looked up.
    clang::Token token_of(const Token& token, llvm::StringRef text) {
        clang::Token result;
        result.startToken();
        result.setKind(clang::tok::raw_identifier);
        result.setLocation(
            unit.create_location(pp.getSourceManager().getMainFileID(), token.range.begin));
        result.setLength(token.range.length());
        result.setRawIdentifierData(text.data() + token.range.begin);
        if(token.text(text).contains('\\')) {
            result.setFlag(clang::Token::NeedsCleaning);
            result.setFlag(clang::Token::HasUCN);
        }
        pp.LookUpIdentifierInfo(result);
        return result;
    }

    void replay_include(const LexicalInfo::Directive& directive,
                        const Token& keyword,
                        const Token& operand,
                        llvm::StringRef text) {
        if(!operand.is_header_name()) {
            return;
        }
        // A spliced directive's header name starts at its splice.
        auto written = operand.text(text);
        written = written.drop_front(written.find_first_of("<\""));
        auto name = written.drop_front().drop_back();
        bool angled = written.front() == '<';
        auto location = unit.create_location(pp.getSourceManager().getMainFileID(),
                                             written.data() - text.data());
        auto file = pp.LookupFile(location,
                                  name,
                                  angled,
                                  nullptr,
                                  nullptr,
                                  nullptr,
                                  nullptr,
                                  nullptr,
                                  nullptr,
                                  nullptr,
                                  nullptr);

        auto include = token_of(keyword, text);
        clang::Token filename;
        filename.startToken();
        filename.setKind(clang::tok::header_name);
        filename.setLocation(location);
        filename.setLength(written.size());
        filename.setLiteralData(written.data());
        auto kind = file ? pp.getHeaderSearchInfo().getFileDirFlavor(*file) : clang::SrcMgr::C_User;
        delegate.InclusionDirective(
            unit.create_location(pp.getSourceManager().getMainFileID(), directive.range.begin),
            include,
            name,
            angled,
            clang::CharSourceRange::getCharRange(location, filename.getEndLoc()),
            file,
            /*SearchPath=*/"",
            /*RelativePath=*/"",
            /*SuggestedModule=*/nullptr,
            /*ModuleImported=*/false,
            kind);
        if(file) {
            delegate.FileSkipped(*file, filename, kind);
        }
    }

    /// The macro is the one the PCH recorded at the name; the name is
    /// where the focus file spells it, as an include's is.
    void replay_define(const clang::Token& name) {
        auto& sm = pp.getSourceManager();
        auto spelled = unit.written_at(name.getLocation());
        auto* identifier = name.getIdentifierInfo();
        for(auto* directive = pp.getLocalMacroDirectiveHistory(identifier); directive;
            directive = directive->getPrevious()) {
            auto* define = llvm::dyn_cast<clang::DefMacroDirective>(directive);
            if(!define) {
                continue;
            }
            auto defined_at = define->getMacroInfo()->getDefinitionLoc();
            if(sm.getFileID(defined_at) == sm.getPreambleFileID() &&
               unit.written_at(defined_at) == spelled) {
                delegate.MacroDefined(name, define);
                return;
            }
        }
    }

    CompilationUnit& unit;
    clang::Preprocessor& pp;
    clang::PPCallbacks& delegate;
    std::uint32_t bound;
    std::vector<std::uint32_t> inactive;
};

/// The view of the disk a .clang-tidy resolution reads, recording each
/// configuration file it looks for: by the hash of the bytes it read,
/// or as absent.
class ConfigReads : public llvm::vfs::ProxyFileSystem {
public:
    ConfigReads() : ProxyFileSystem(llvm::makeIntrusiveRefCnt<vfs::View>()) {}

    std::vector<ReportedInput> files;

    llvm::ErrorOr<llvm::vfs::Status> status(const llvm::Twine& path) override {
        // clang bug: clang-tidy's walk up a Windows path ends at the bare
        // drive (`c:`, the parent of `c:\`), which made absolute would name
        // the current directory's path on that drive: it is the drive's root.
        llvm::SmallString<256> storage;
        auto spelled = path.toStringRef(storage);
        if(!spelled.empty() && llvm::StringRef(path::root(spelled).name) == spelled) {
            return ProxyFileSystem::status(spelled + "/");
        }
        auto status = ProxyFileSystem::status(path);
        if(!status && is_config(path)) {
            files.push_back({.path = path.str(), .absent = true});
        }
        return status;
    }

    llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>>
        openFileForRead(const llvm::Twine& path) override {
        auto file = ProxyFileSystem::openFileForRead(path);
        if(!file || !is_config(path)) {
            return file;
        }
        auto status = (*file)->status();
        auto buffer = (*file)->getBuffer(path);
        if(!status || !buffer) {
            return status ? buffer.getError() : status.getError();
        }
        files.push_back({.path = path.str(), .hash = vfs::content_hash((*buffer)->getBuffer())});
        return std::make_unique<ReadFile>(*status, std::move(*buffer));
    }

private:
    /// The bytes a recorded read hands on, so the provider parses the file
    /// the record hashed.
    class ReadFile : public llvm::vfs::File {
    public:
        ReadFile(llvm::vfs::Status status, std::unique_ptr<llvm::MemoryBuffer> buffer) :
            stat(std::move(status)), buffer(std::move(buffer)) {}

        llvm::ErrorOr<llvm::vfs::Status> status() override {
            return stat;
        }

        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>>
            getBuffer(const llvm::Twine& name, std::int64_t, bool, bool) override {
            return llvm::MemoryBuffer::getMemBufferCopy(buffer->getBuffer(), name);
        }

        std::error_code close() override {
            return {};
        }

    private:
        llvm::vfs::Status stat;
        std::unique_ptr<llvm::MemoryBuffer> buffer;
    };

    static bool is_config(const llvm::Twine& path) {
        llvm::SmallString<256> storage;
        return path::filename(path.toStringRef(storage)) == ".clang-tidy";
    }
};

/// clang-tidy's defaults with no checks. getDefaults instantiates every
/// check factory, which are registered at link time.
const clang::tidy::ClangTidyOptions& default_options() {
    const static auto options = [] {
        auto opts = clang::tidy::ClangTidyOptions::getDefaults();
        opts.Checks->clear();
        return opts;
    }();
    return options;
}

/// clang-tidy's own provider, but for a configuration file that does not
/// parse: clang-tidy prints why and reads on as if the file were absent;
/// this reads on the same, keeping why.
struct ConfigFiles : clang::tidy::FileOptionsProvider {
    explicit ConfigFiles(llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> disk) :
        FileOptionsProvider(clang::tidy::ClangTidyGlobalOptions(),
                            default_options(),
                            clang::tidy::ClangTidyOptions(),
                            std::move(disk)) {
        ConfigHandlers = {
            {".clang-tidy", [this](llvm::MemoryBufferRef config) { return parse(config); }},
        };
    }

    /// Each configuration file that did not parse, as the parser reports it.
    std::string error;

    /// The places in them the parser's messages point at.
    std::vector<ConfigIssue> locations;

    /// See TidyResolution::texts.
    std::vector<ConfigText> texts;

    llvm::ErrorOr<clang::tidy::ClangTidyOptions> parse(llvm::MemoryBufferRef bytes) {
        // Parsed as its text, so the parser's lines, columns and places are
        // where the editor shows them.
        llvm::MemoryBufferRef config(vfs::without_bom(bytes.getBuffer()),
                                     bytes.getBufferIdentifier());
        auto hash = vfs::content_hash(bytes.getBuffer());
        texts.push_back({
            .path = config.getBufferIdentifier().str(),
            .hash = hash,
            .text = config.getBuffer().str(),
        });
        std::string messages;
        llvm::raw_string_ostream os(messages);
        auto parsed = clang::tidy::parseConfigurationWithDiags(
            config,
            [&](const llvm::SMDiagnostic& diagnostic) {
                diagnostic.print(nullptr, os, /*ShowColors=*/false);
                if(auto at = diagnostic.getLoc(); at.isValid()) {
                    auto offset =
                        static_cast<std::uint32_t>(at.getPointer() - config.getBufferStart());
                    locations.push_back({
                        .path = config.getBufferIdentifier().str(),
                        .hash = hash,
                        .range = {offset, offset},
                        .message = diagnostic.getMessage().str(),
                    });
                }
            });
        if(parsed) {
            return parsed;
        }
        error += std::format("Invalid .clang-tidy {}:\n{}", config.getBufferIdentifier(), messages);
        clang::tidy::ClangTidyOptions absent;
        absent.InheritParentConfig = true;
        return absent;
    }
};

/// Whether `check` is measured fast enough to run on every edit.
bool is_fast_check(llvm::StringRef check) {
    static auto fast = llvm::StringMap<bool>{
#define FAST(CHECK, TIME) {#CHECK, true},
#define SLOW(CHECK, TIME) {#CHECK, false},
// todo: move me to llvm toolchain headers.
#include "compile/tidy_check_costs.inc"
    };

    auto it = fast.find(check);
    return it != fast.end() && it->second;
}

/// Every check clang-tidy registers.
const tidy::ClangTidyCheckFactories& all_checks() {
    const static auto factories = [] {
        tidy::ClangTidyCheckFactories factories;
        for(const auto& e: tidy::ClangTidyModuleRegistry::entries()) {
            e.instantiate()->addCheckFactories(factories);
        }
        return factories;
    }();
    return factories;
}

tidy::ClangTidyCheckFactories get_fast_checks(const tidy::ClangTidyCheckFactories& all) {
    tidy::ClangTidyCheckFactories fast;
    for(const auto& factory: all) {
        if(is_fast_check(factory.getKey())) {
            fast.registerCheckFactory(factory.first(), factory.second);
        }
    }
    return fast;
}

/// The Checks glob list a run of `params` enables.
std::string enabled_checks(const TidyParams& params, bool batch) {
    // These default checks are chosen for:
    //  - low false-positive rate
    //  - providing a lot of value
    //  - being reasonably efficient
    const static std::string default_checks = llvm::join_items(",",
                                                               "readability-misleading-indentation",
                                                               "readability-deleted-default",
                                                               "bugprone-integer-division",
                                                               "bugprone-sizeof-expression",
                                                               "bugprone-suspicious-missing-comma",
                                                               "bugprone-unused-raii",
                                                               "bugprone-unused-return-value",
                                                               "misc-unused-using-decls",
                                                               "misc-unused-alias-decls",
                                                               "misc-definitions-in-headers");
    const static std::string bad_checks =
        llvm::join_items(",",
                         // We want this list to start with a separator to
                         // simplify appending in the lambda. So including an
                         // empty string here will force that.
                         "",
                         // Check records the IWYU pragmas and which headers
                         // are self-contained as the compile enters each
                         // header, which a compile against a PCH never does
                         // for the preamble's.
                         "-misc-include-cleaner",

                         // Check relies on seeing conditional directives, which
                         // the preamble replay leaves out.
                         "-llvm-header-guard",
                         "-modernize-macro-to-enum",
                         "-cppcoreguidelines-macro-to-enum",

                         // clang bug: the check can choke on invalid
                         // (intermediate) c++ code, as code mid-edit often is.
                         "-bugprone-use-after-move",
                         // clang bug: the check uses dataflow analysis, which
                         // might hang/crash unexpectedly on incomplete code.
                         "-bugprone-unchecked-optional-access",
                         "-abseil-unchecked-statusor-access");

    // A batch run is clang-tidy's: its default list, the compiler's
    // warnings, which a configuration's Checks extend, so they stay
    // findings unless it says -*. (The static analyzer, the rest of that
    // list, is not built in.) The editor's is clangd's: its default checks
    // (clang::clangd::provideDefaultChecks) without a configuration, which
    // never gates the compiler's warnings.
    std::string checks;
    if(batch) {
        checks =
            params.checks.empty() ? "clang-diagnostic-*" : "clang-diagnostic-*," + params.checks;
    } else {
        checks = params.checks.empty() ? default_checks : params.checks;
    }
    // clang::clangd::disableUnusableChecks, after the configuration's own
    // list so that no configuration enables them again. A batch run never
    // parses code mid-edit.
    if(!batch) {
        checks += bad_checks;
    }
    // clang bug: performance-use-std-move looks for a record's move
    // assignment among the methods it has, and ends in llvm_unreachable when
    // it is not there, which a release LLVM compiles into running past the
    // last one: a record from a PCH or a module crashes the worker that way.
    // LIMITATION: the check never runs, in the editor or in `clice lint`,
    // whatever the configuration says.
    checks += ",-performance-use-std-move";
    return checks;
}

tidy::ClangTidyOptions create_options(const TidyParams& params, bool batch) {
    tidy::ClangTidyOptions opts = default_options();

    // clang::clangd::provideEnvironment, under the configuration's own.
    if(params.user) {
        opts.User = *params.user;
    } else if(std::string user; !sys::user_name(user)) {
        opts.User = std::move(user);
    }
    opts.Checks = enabled_checks(params, batch);
    for(auto& [key, value]: params.options) {
        opts.CheckOptions.insert_or_assign(key, tidy::ClangTidyOptions::ClangTidyValue(value));
    }
    if(!params.warnings_as_errors.empty()) {
        opts.WarningsAsErrors = params.warnings_as_errors;
    }
    opts.HeaderFilterRegex = params.header_filter;
    opts.ExcludeHeaderFilterRegex = params.exclude_header_filter;
    opts.SystemHeaders = params.system_headers;
    if(params.header_file_extensions) {
        opts.HeaderFileExtensions = params.header_file_extensions;
    }
    if(params.implementation_file_extensions) {
        opts.ImplementationFileExtensions = params.implementation_file_extensions;
    }
    if(!params.extra_args.empty()) {
        opts.ExtraArgs = params.extra_args;
    }
    if(!params.extra_args_before.empty()) {
        opts.ExtraArgsBefore = params.extra_args_before;
    }
    return opts;
}

}  // namespace

CommandExtraArgs command_extra_args(const TidyParams& params) {
    // -Wp,/-Wl,/-Wa, are driver pass-throughs, not warning flags: they
    // must reach the command, while true -W warning flags stay on the
    // warning-options path where the Checks gate applies.
    auto non_warning = [](llvm::StringRef ref) {
        return !ref.starts_with("-W") || ref.starts_with("-Wp,") || ref.starts_with("-Wl,") ||
               ref.starts_with("-Wa,");
    };
    // A -X<tool> forwards its next token, so the pair is kept or dropped
    // as one unit by its operand — a lone survivor would consume
    // whatever follows it on the final command (the source path, say).
    auto forwards_operand = [](llvm::StringRef ref) {
        return ref == "-Xclang" || ref == "-Xpreprocessor" || ref == "-Xlinker" ||
               ref == "-Xassembler" || ref.starts_with("-Xarch_");
    };
    auto filter_into = [&](llvm::ArrayRef<std::string> args, std::vector<std::string>& out) {
        for(std::size_t i = 0; i < args.size(); i += 1) {
            llvm::StringRef ref(args[i]);
            if(forwards_operand(ref) && i + 1 < args.size()) {
                if(non_warning(args[i + 1])) {
                    out.push_back(args[i]);
                    out.push_back(args[i + 1]);
                }
                i += 1;
            } else if(non_warning(ref)) {
                out.push_back(args[i]);
            }
        }
    };
    CommandExtraArgs split;
    filter_into(params.extra_args_before, split.prepend);
    filter_into(params.extra_args, split.append);
    split.remove = params.removed_args;
    return split;
}

namespace {

// Filter for clang diagnostics groups enabled by CTOptions.Checks.
//
// These are check names like clang-diagnostics-unused.
// Note that unlike -Wunused, clang-diagnostics-unused does not imply
// subcategories like clang-diagnostics-unused-function.
//
// This is used to determine which diagnostics can be enabled by ExtraArgs in
// the clang-tidy configuration.
class DiagnosticGroups {
    // Whether all diagnostic groups are enabled by default.
    // True if we've seen clang-diagnostic-*.
    bool default_enable = false;
    // Set of diag::Group whose enablement != default_enable.
    // If default_enable is false, this is foo where we've seen clang-diagnostic-foo.
    llvm::DenseSet<unsigned> exceptions;

public:
    DiagnosticGroups(llvm::StringRef checks) {
        constexpr llvm::StringLiteral CDPrefix = "clang-diagnostic-";

        llvm::StringRef check;
        while(!checks.empty()) {
            std::tie(check, checks) = checks.split(',');
            check = check.trim();

            if(check.empty()) {
                continue;
            }

            bool enable = !check.consume_front("-");
            bool glob = check.consume_back("*");
            if(glob) {
                // Is this clang-diagnostic-*, or *, or so?
                // (We ignore all other types of globs).
                if(CDPrefix.starts_with(check)) {
                    default_enable = enable;
                    exceptions.clear();
                }
                continue;
            }

            // In "*,clang-diagnostic-foo", the latter is a no-op.
            if(default_enable == enable) {
                continue;
            }
            // The only non-glob entries we care about are clang-diagnostic-foo.
            if(!check.consume_front(CDPrefix)) {
                continue;
            }

            if(auto group = clang::DiagnosticIDs::getGroupForWarningOption(check)) {
                exceptions.insert(static_cast<unsigned>(*group));
            }
        }
    }

    bool operator()(clang::diag::Group group_id) const {
        return exceptions.contains(static_cast<unsigned>(group_id)) ? !default_enable
                                                                    : default_enable;
    }
};

// Find -W<group> and -Wno-<group> options in extra_args and apply them to diags.
//
// This is used to handle extra_args in clang-tidy configuration.
// We don't use clang's standard handling of this as we want slightly different
// behavior (e.g. we want to exclude these from -Wno-error).
void apply_warning_options(llvm::ArrayRef<std::string> extra_args,
                           llvm::function_ref<bool(clang::diag::Group)> enable_groups,
                           clang::DiagnosticsEngine& diags) {
    for(llvm::StringRef group: extra_args) {
        // Only handle args that are of the form -W[no-]<group>.
        // FIXME: -Werror, -Werror=<group> and -Wno-error=<group> are skipped
        // here and command_extra_args withholds them from the command too, so
        // the severity change they ask for never takes effect.
        llvm::SmallVector<clang::diag::kind> members;
        if(!group.consume_front("-W") || group.empty()) {
            continue;
        }
        bool enable = !group.consume_front("no-");
        if(diags.getDiagnosticIDs()->getDiagnosticsInGroup(clang::diag::Flavor::WarningOrError,
                                                           group,
                                                           members)) {
            continue;
        }

        // Upgrade (or downgrade) the severity of each diagnostic in the group.
        // If -Werror is on, newly added warnings will be treated as errors.
        // We don't want this, so keep track of them to fix afterwards.
        bool needs_werror_exclusion = false;
        for(clang::diag::kind id: members) {
            if(enable) {
                if(diags.getDiagnosticLevel(id, clang::SourceLocation()) <
                   clang::DiagnosticsEngine::Warning) {
                    auto group = diags.getDiagnosticIDs()->getGroupForDiag(id);
                    if(!group || !enable_groups(*group)) {
                        continue;
                    }
                    diags.setSeverity(id, clang::diag::Severity::Warning, clang::SourceLocation());
                    if(diags.getWarningsAsErrors()) {
                        needs_werror_exclusion = true;
                    }
                }
            } else {
                diags.setSeverity(id, clang::diag::Severity::Ignored, clang::SourceLocation());
            }
        }
        if(needs_werror_exclusion) {
            // FIXME: there's no API to suppress -Werror for single diagnostics.
            // In some cases with sub-groups, we may end up erroneously
            // downgrading diagnostics that were -Werror in the compile command.
            diags.setDiagnosticGroupWarningAsError(group, false);
        }
    }
}

/// The messages of the diagnostics a context reports.
struct MessageRecorder : clang::DiagnosticConsumer {
    std::vector<std::string> messages;

    void HandleDiagnostic(clang::DiagnosticsEngine::Level,
                          const clang::Diagnostic& diagnostic) override {
        llvm::SmallString<256> text;
        diagnostic.FormatDiagnostic(text);
        llvm::StringRef message(text);
        message.consume_back(" [clang-tidy-config]");
        messages.push_back(message.str());
    }
};

/// The editor shape's checks, made as createChecksForLanguage makes them
/// but each reporting through an engine of its own as it is made: the
/// warnings it gives about the configuration go to the checker's
/// config_warnings with its name, not to the compile's diagnostics.
std::vector<std::unique_ptr<ClangTidyCheck>> make_checks(const ClangTidyCheckFactories& factories,
                                                         ClangTidyChecker& checker,
                                                         clang::CompilerInstance& instance) {
    auto& context = checker.context;
    MessageRecorder recorder;
    clang::DiagnosticOptions options;
    clang::DiagnosticsEngine engine(instance.getDiagnostics().getDiagnosticIDs(),
                                    options,
                                    &recorder,
                                    /*ShouldOwnClient=*/false);
    context.setDiagnosticsEngine(nullptr, &engine);
    std::vector<std::unique_ptr<ClangTidyCheck>> checks;
    for(const auto& factory: factories) {
        auto name = factory.getKey();
        if(!context.isCheckEnabled(name)) {
            continue;
        }
        auto check = factory.getValue()(name, &context);
        for(auto& message: recorder.messages) {
            checker.config_warnings.push_back({.check = name.str(), .message = std::move(message)});
        }
        recorder.messages.clear();
        if(check->isLanguageVersionSupported(context.getLangOpts())) {
            checks.push_back(std::move(check));
        }
    }
    context.setDiagnosticsEngine(
        std::make_unique<clang::DiagnosticOptions>(instance.getDiagnosticOpts()),
        &instance.getDiagnostics());
    return checks;
}

/// The first offset in `text` spelling `name` whole: an option's key holds
/// its check's name (`readability-braces-around-statements.ShortStatementLines`),
/// and so can a longer check's (`google-readability-braces-around-statements`).
std::optional<std::uint32_t> find_name(llvm::StringRef text, llvm::StringRef name) {
    auto in_name = [](char c) {
        return clang::isAsciiIdentifierContinue(c) || c == '-' || c == '.';
    };
    for(auto at = text.find(name); at != llvm::StringRef::npos; at = text.find(name, at + 1)) {
        auto end = at + name.size();
        if((at == 0 || !in_name(text[at - 1])) && (end == text.size() || !in_name(text[end]))) {
            return static_cast<std::uint32_t>(at);
        }
    }
    return std::nullopt;
}

/// Where a warning `check` gave about the configuration goes among the
/// configuration files `texts`: the file, and the range in it
/// (locate_warnings).
std::pair<const ConfigText*, LocalSourceRange> place(llvm::ArrayRef<ConfigText> texts,
                                                     llvm::StringRef check,
                                                     llvm::StringRef message) {
    llvm::SmallVector<llvm::StringRef> names;
    llvm::SmallVector<llvm::StringRef> pieces;
    message.split(pieces, '\'');
    for(std::size_t i = 1; i < pieces.size(); i += 2) {
        if(auto option = pieces[i]; option.consume_front(check) && option.starts_with(".")) {
            names.push_back(pieces[i]);
        }
    }
    names.push_back(check);
    for(auto name: names) {
        for(auto& file: texts) {
            if(auto at = find_name(file.text, name)) {
                return {
                    &file,
                    {*at, *at + static_cast<std::uint32_t>(name.size())}
                };
            }
        }
    }
    return {
        &texts.front(),
        {0, 0}
    };
}

}  // namespace

ClangTidyChecker::ClangTidyChecker(std::unique_ptr<ClangTidyOptionsProvider> provider,
                                   clang::ast_matchers::MatchFinder::MatchFinderOptions options) :
    context(std::move(provider)), finder(options) {}

clang::DiagnosticsEngine::Level
    ClangTidyChecker::adjust_level(clang::DiagnosticsEngine::Level level,
                                   const clang::Diagnostic& diag) {
    if(checks.empty()) {
        return level;
    }
    std::string tidy_diag = context.getCheckName(diag.getID());
    if(tidy_diag.empty()) {
        return level;
    }
    // The configuration's warnings show on its file (config_warnings); a
    // check reading it again for another file's directory
    // (readability-identifier-naming) gives them again.
    if(tidy_diag == "clang-tidy-config") {
        return clang::DiagnosticsEngine::Ignored;
    }
    // Check for suppression comment. Skip checking diagnostics outside the
    // focus file and forbid I/O: that function would otherwise read the
    // source buffers of preamble files. A NOLINT comment that pairs with
    // none is an error of clang-tidy's own, which the editor leaves out,
    // as clangd does. We let suppression comments take precedence over
    // warning-as-error to match clang-tidy's behaviour.
    llvm::SmallVector<clang::tooling::Diagnostic, 1> tidy_suppressed_errors;
    if(diag.hasSourceManager() && in_focus_file(diag.getLocation(), diag.getSourceManager()) &&
       context.shouldSuppressDiagnostic(level,
                                        diag,
                                        tidy_suppressed_errors,
                                        /*AllowIO=*/false,
                                        /*EnableNolintBlocks=*/true)) {
        return clang::DiagnosticsEngine::Ignored;
    }
    // The compiler decides its own diagnostics in system macros: an error
    // there stays one.
    if(!context.isCompilerDiagnostic(diag.getID()) &&
       !context.getOptions().SystemHeaders.value_or(false) && diag.hasSourceManager() &&
       diag.getSourceManager().isInSystemMacro(diag.getLocation())) {
        return clang::DiagnosticsEngine::Ignored;
    }

    // Check for warning-as-error.
    if(level == clang::DiagnosticsEngine::Warning && context.treatAsError(tidy_diag)) {
        return clang::DiagnosticsEngine::Error;
    }
    return level;
}

void ClangTidyChecker::adjust_diag(Diagnostic& diag) {
    std::string tidy_diag = context.getCheckName(diag.id.value);
    // A compiler diagnostic stays the compiler's.
    if(tidy_diag.empty() || context.isCompilerDiagnostic(diag.id.value)) {
        return;
    }
    diag.id.name = names.save(tidy_diag);
    diag.id.source = DiagnosticSource::ClangTidy;
    // clang-tidy bakes the name into diagnostic messages. Strip it out.
    // It would be much nicer to make clang-tidy not do this.
    llvm::StringRef rest(diag.message);
    if(rest.consume_back("]") && rest.consume_back(diag.id.name) && rest.consume_back(" [")) {
        diag.message.resize(rest.size());
    }
}

std::unique_ptr<ClangTidyChecker> configure(CompilationUnit& unit,
                                            clang::CompilerInstance& instance,
                                            const TidyParams& params,
                                            bool batch,
                                            std::uint32_t preamble_bound,
                                            llvm::ArrayRef<std::uint32_t> preamble_inactive) {
    auto file_name = instance.getFrontendOpts().Inputs[0].getFile();
    tidy::ClangTidyOptions opts = create_options(params, batch);

    {
        // If clang-tidy is configured to emit clang warnings, we should too.
        //
        // Such clang-tidy configuration consists of two parts:
        //   - ExtraArgs: ["-Wfoo"] causes clang to produce the warnings
        //   - Checks: "clang-diagnostic-foo" prevents clang-tidy filtering them out
        //
        // In clang-tidy, diagnostics are emitted if they pass both checks.
        // When groups contain subgroups, -Wparent includes the child, but
        // clang-diagnostic-parent does not.
        //
        // We *don't* want to change the compile command directly. This can have
        // too many unexpected effects: breaking the command, interactions with
        // -- and -Werror, etc. Besides, we've already parsed the command.
        // Instead we parse the -W<group> flags and handle them directly.
        //
        // Similarly, we don't want to use Checks to filter clang diagnostics after
        // they are generated, as this spreads clang-tidy emulation everywhere.
        // Instead, we just use these to filter which extra diagnostics we enable.
        auto& diags = instance.getDiagnostics();
        DiagnosticGroups groups(opts.Checks ? *opts.Checks : llvm::StringRef());
        if(opts.ExtraArgsBefore) {
            apply_warning_options(*opts.ExtraArgsBefore, groups, diags);
        }
        if(opts.ExtraArgs) {
            apply_warning_options(*opts.ExtraArgs, groups, diags);
        }
    }

    tidy::ClangTidyCheckFactories factories =
        batch || params.slow_checks ? all_checks() : get_fast_checks(all_checks());
    // Like clang-tidy: nodes in system headers are not even matched unless
    // the configuration asks for their findings.
    clang::ast_matchers::MatchFinder::MatchFinderOptions finder_options;
    finder_options.IgnoreSystemHeaders = !opts.SystemHeaders.value_or(false);
    std::unique_ptr<ClangTidyChecker> checker = std::make_unique<ClangTidyChecker>(
        std::make_unique<tidy::DefaultOptionsProvider>(tidy::ClangTidyGlobalOptions(), opts),
        finder_options);
    checker->batch = batch;

    // A batch run's checks report through an engine of their own, as in
    // clang-tidy: the compiler's stops reporting after a fatal error (a
    // missing header) and applies the command's -Werror and -w to them.
    // The compiler's diagnostics reach the findings through the unit's
    // recorder.
    if(batch) {
        auto options = std::make_unique<clang::DiagnosticOptions>();
        checker->engine =
            std::make_unique<clang::DiagnosticsEngine>(instance.getDiagnostics().getDiagnosticIDs(),
                                                       *options,
                                                       &checker->findings,
                                                       /*ShouldOwnClient=*/false);
        checker->engine->setSourceManager(&instance.getSourceManager());
        checker->context.setDiagnosticsEngine(std::move(options), checker->engine.get());
        checker->findings.BeginSourceFile(instance.getLangOpts(), &instance.getPreprocessor());
    } else {
        checker->context.setDiagnosticsEngine(
            std::make_unique<clang::DiagnosticOptions>(instance.getDiagnosticOpts()),
            &instance.getDiagnostics());
    }
    checker->context.setASTContext(&instance.getASTContext());
    checker->context.setCurrentFile(file_name);
    checker->context.setSelfContainedDiags(true);
    checker->checks = batch ? factories.createChecksForLanguage(&checker->context)
                            : make_checks(factories, *checker, instance);
    LOG_DEBUG("Tidy configured for {}: {} checks of {}",
              file_name,
              checker->checks.size(),
              *opts.Checks);
    clang::Preprocessor* pp = &instance.getPreprocessor();
    for(const auto& check: checker->checks) {
        check->registerPPCallbacks(instance.getSourceManager(), pp, pp);
        check->registerMatchers(&checker->finder);
    }
    // The checks' callbacks are all the preprocessor has yet: the replay
    // reaches them alone, never the unit's own recorders added later.
    if(preamble_bound != 0 && pp->getPPCallbacks()) {
        pp->addPPCallbacks(std::make_unique<PreambleReplay>(unit,
                                                            *pp,
                                                            *pp->getPPCallbacks(),
                                                            preamble_bound,
                                                            preamble_inactive));
    }
    return checker;
}

std::vector<std::string> slow_checks(const TidyParams& params) {
    auto options = default_options();
    options.Checks = enabled_checks(params, /*batch=*/false);
    ClangTidyContext context(
        std::make_unique<DefaultOptionsProvider>(ClangTidyGlobalOptions(), std::move(options)));
    std::vector<std::string> slow;
    for(const auto& factory: all_checks()) {
        auto name = factory.getKey();
        if(!is_fast_check(name) && context.isCheckEnabled(name)) {
            slow.push_back(name.str());
        }
    }
    ranges::sort(slow);
    return slow;
}

std::vector<ConfigIssue> locate_warnings(const TidyResolution& resolution,
                                         llvm::ArrayRef<ConfigWarning> warnings) {
    // Checks under their default options give none: a warning comes of a
    // configuration file's.
    assert(warnings.empty() || !resolution.texts.empty());
    std::vector<ConfigIssue> located;
    for(auto& warning: warnings) {
        auto [file, range] = place(resolution.texts, warning.check, warning.message);
        located.push_back({
            .path = file->path,
            .hash = file->hash,
            .range = range,
            .message = warning.message,
        });
    }
    return located;
}

TidyResolution resolve_tidy_params(llvm::StringRef file) {
    // clang-tidy's own provider: walks the file's ancestor directories
    // reading .clang-tidy, honoring InheritParentConfig. The defaults
    // carry no checks, so a tree without any configuration resolves to an
    // empty list and the consumer's built-in default set applies.
    auto reads = llvm::makeIntrusiveRefCnt<ConfigReads>();
    ConfigFiles provider(reads);
    auto opts = provider.getOptions(file);

    TidyResolution resolution;
    resolution.error = llvm::StringRef(provider.error).rtrim().str();
    resolution.locations = std::move(provider.locations);
    resolution.texts = std::move(provider.texts);
    // clang-tidy reads an extension without its dot, in letters and digits;
    // the context a run builds reports any other through a diagnostics
    // engine it cannot have yet, and crashes.
    for(auto [option, extensions]: {
            std::pair{"HeaderFileExtensions",         &opts.HeaderFileExtensions        },
            std::pair{"ImplementationFileExtensions", &opts.ImplementationFileExtensions},
    }) {
        if(!*extensions) {
            continue;
        }
        auto invalid = ranges::find_if(**extensions, [](llvm::StringRef extension) {
            return !ranges::all_of(extension.trim(), clang::isAlphanumeric);
        });
        if(invalid != (*extensions)->end()) {
            if(!resolution.error.empty()) {
                resolution.error += '\n';
            }
            resolution.error += std::format(
                "{} lists `{}`, but clang-tidy takes an extension without its dot, in letters "
                "and digits (`h`, not `.h`)",
                option,
                *invalid);
            extensions->reset();
        }
    }
    auto& params = resolution.params;
    params.checks = opts.Checks.value_or(std::string());
    for(auto& [key, value]: opts.CheckOptions) {
        params.options.emplace_back(key.str(), value.Value);
    }
    // Deterministic plan bytes: the option map's iteration order is not.
    ranges::sort(params.options);
    params.warnings_as_errors = opts.WarningsAsErrors.value_or(std::string());
    params.header_filter = opts.HeaderFilterRegex.value_or(std::string());
    params.exclude_header_filter = opts.ExcludeHeaderFilterRegex.value_or(std::string());
    params.system_headers = opts.SystemHeaders.value_or(false);
    params.header_file_extensions = opts.HeaderFileExtensions;
    params.implementation_file_extensions = opts.ImplementationFileExtensions;
    params.extra_args = opts.ExtraArgs.value_or(std::vector<std::string>());
    params.extra_args_before = opts.ExtraArgsBefore.value_or(std::vector<std::string>());
    params.removed_args = opts.RemovedArgs.value_or(std::vector<std::string>());
    params.user = opts.User;
    // clice's clang-tidy is built without query-based checks.
    if(opts.CustomChecks && !opts.CustomChecks->empty() && resolution.error.empty()) {
        resolution.error =
            "CustomChecks are not supported: clice's clang-tidy is built without "
            "query-based checks";
    }
    resolution.files = std::move(reads->files);
    return resolution;
}

}  // namespace clice::tidy

namespace clice {

auto CompilationUnit::take_tidy_findings() -> std::vector<clang::tidy::ClangTidyError> {
    assert(checker && checker->batch && "take_tidy_findings: no batch clang-tidy run");
    auto findings = checker->findings.take();
    auto in_text = [&](clang::tooling::DiagnosticMessage& message) {
        if(message.FilePath.empty()) {
            return;
        }
        message.FileOffset = decompose(file_id(message.FilePath), message.FileOffset).offset;
    };
    for(auto& finding: findings) {
        if(auto it = reworded.find(finding.Message.Message); it != reworded.end()) {
            finding.Message.Message = it->second;
        }
        in_text(finding.Message);
        for(auto& note: finding.Notes) {
            in_text(note);
        }
    }
    return findings;
}

auto CompilationUnit::tidy_config_warnings() -> llvm::ArrayRef<tidy::ConfigWarning> {
    if(!checker) {
        return {};
    }
    return checker->config_warnings;
}

}  // namespace clice
