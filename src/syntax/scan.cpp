module clice;

import :command.invocation;
import :syntax.lexer;
import :syntax.scan;
import :vfs.file_system;
import :vfs.path;

namespace clice {

/// Whether a line of the text starts with `module` or `export module`.
static bool declares_module(llvm::StringRef content) {
    Lexer lexer(content, dialect_of());
    while(true) {
        auto token = lexer.advance();
        if(token.is_eof()) {
            return false;
        }
        if(!token.is_at_start_of_line || !token.is_identifier()) {
            continue;
        }
        if(token.text(content) == "export") {
            token = lexer.advance();
        }
        if(token.is_identifier() && token.text(content) == "module") {
            return true;
        }
    }
}

ScanResult scan_quick(llvm::StringRef content) {
    namespace dds = clang::dependency_directives_scan;

    ScanResult result;
    result.utf8 = simdjson::validate_utf8(content.data(), content.size());

    llvm::SmallVector<dds::Token> tokens;
    llvm::SmallVector<dds::Directive> directives;

    if(clang::scanSourceForDependencyDirectives(content, tokens, directives)) {
        // A precise scan lexes text the directive scanner rejects in full,
        // and the preprocessor reads a module declaration in it — one the
        // scanner balks at, as with its `;` on the next line, included.
        result.directives_hash = llvm::xxh3_64bits(content);
        result.need_preprocess = declares_module(content);
        return result;
    }

    // Most source files have 10-30 includes; pre-allocate to avoid reallocs.
    result.includes.reserve(std::min<std::size_t>(directives.size(), 32));

    int conditional_depth = 0;
    llvm::SmallString<1024> stream;

    for(auto& dir: directives) {
        stream.push_back(static_cast<char>(dir.Kind));
        for(auto& tok: dir.Tokens) {
            // The flags tell `F(x)` from `F (x)` in a #define.
            stream += content.substr(tok.Offset, tok.Length);
            stream.append(reinterpret_cast<const char*>(&tok.Flags),
                          reinterpret_cast<const char*>(&tok.Flags) + sizeof(tok.Flags));
        }
        switch(dir.Kind) {
            case dds::pp_if:
            case dds::pp_ifdef:
            case dds::pp_ifndef: {
                conditional_depth += 1;
                break;
            }
            case dds::pp_endif: {
                if(conditional_depth > 0) {
                    conditional_depth -= 1;
                }
                break;
            }
            case dds::pp_elif:
            case dds::pp_elifdef:
            case dds::pp_elifndef:
            case dds::pp_else: {
                break;
            }
            case dds::pp_include:
            case dds::pp_include_next:
            case dds::pp_import:
            case dds::pp___include_macros: {
                // Find the header token (string_literal or header_name).
                for(auto& tok: dir.Tokens) {
                    if(tok.is(clang::tok::header_name) || tok.is(clang::tok::string_literal)) {
                        auto name = content.substr(tok.Offset, tok.Length);
                        // Strip <> or "" delimiters.
                        if(name.size() >= 2) {
                            bool angled = name.front() == '<';
                            ScanResult::IncludeInfo info;
                            info.path = std::string(name.substr(1, name.size() - 2));
                            info.offset = dir.Tokens.front().Offset;
                            info.name_offset = tok.Offset;
                            info.name_length = tok.Length;
                            info.conditional = conditional_depth > 0;
                            info.conditional_depth = static_cast<std::uint16_t>(conditional_depth);
                            info.is_angled = angled;
                            info.is_include_next = dir.Kind == dds::pp_include_next;
                            result.includes.push_back(std::move(info));
                        }
                        break;
                    }
                }
                break;
            }
            case dds::cxx_import_decl:
            case dds::cxx_export_import_decl: {
                result.has_import = true;
                break;
            }
            case dds::cxx_module_decl:
            case dds::cxx_export_module_decl: {
                if(conditional_depth > 0) {
                    // The name needs scan_module_decl(); keep scanning —
                    // includes and import detection past this point are
                    // still lexical truth.
                    result.need_preprocess = true;
                    break;
                }

                // Collect module name from tokens: skip keywords, then
                // collect identifiers, '.', ':'.
                std::string module_name;
                bool seen_module_keyword = false;
                for(auto& tok: dir.Tokens) {
                    if(!seen_module_keyword) {
                        if(tok.is(clang::tok::raw_identifier)) {
                            auto spelling = content.substr(tok.Offset, tok.Length);
                            if(spelling == "module") {
                                seen_module_keyword = true;
                            }
                        }
                        continue;
                    }
                    if(tok.is(clang::tok::raw_identifier)) {
                        module_name += content.substr(tok.Offset, tok.Length);
                    } else if(tok.is(clang::tok::period)) {
                        module_name += '.';
                    } else if(tok.is(clang::tok::colon)) {
                        module_name += ':';
                    }
                }

                result.is_interface_unit = dir.Kind == dds::cxx_export_module_decl;
                result.in_global_fragment = module_name.empty();
                result.module_name = std::move(module_name);
                break;
            }
            default: {
                break;
            }
        }
    }

    result.directives_hash = llvm::xxh3_64bits(stream);
    return result;
}

namespace {

class DirectivesGetter : public clang::DependencyDirectivesGetter {
public:
    DirectivesGetter(clang::CompilerInstance* instance, DirectiveCache& cache) :
        instance(instance), cache(&cache) {}

    /// A module the scan compiles has a source manager of its own, whose
    /// buffers this one cannot see: it lexes them as text.
    std::unique_ptr<clang::DependencyDirectivesGetter> cloneFor(clang::FileManager&) override {
        return std::make_unique<DirectivesGetter>(nullptr, *cache);
    }

    std::optional<llvm::ArrayRef<clang::dependency_directives_scan::Directive>>
        operator()(clang::FileEntryRef file) override {
        if(!instance || file == scanned) {
            return std::nullopt;
        }
        // The very bytes the lexer reads: the source manager keeps them for
        // every entry of the file.
        auto buffer = instance->getSourceManager().getMemoryBufferForFileOrNone(file);
        if(!buffer) {
            return std::nullopt;
        }
        auto bytes = buffer->getBuffer();
        auto [known, fresh] = files.try_emplace(&file.getFileEntry());
        if(fresh) {
            known->second = {input_path(instance->getFileManager(), file),
                             vfs::content_hash(bytes)};
        }
        auto entry = cache->directives(known->second.path, known->second.hash, bytes);
        if(!entry) {
            return std::nullopt;
        }
        held.push_back(entry);
        return llvm::ArrayRef(entry->directives);
    }

    /// Lexed by clang's ordinary lexer, not from its directives: the scanned
    /// file is the text being typed.
    /// clang bug: the directives lexer breaks on half-typed directives (an
    /// `#if(` cut off at the end of the buffer, `import <header>;`) where the
    /// ordinary lexer reports an error — the scan runs in the master process,
    /// where a crash ends the server (clice-io/clice#1057 item 16).
    clang::OptionalFileEntryRef scanned;

    /// The files read for their directives, by the path the file table
    /// names them and the hash of their bytes (ScanResult::deps).
    struct Read {
        std::string path;

        std::uint64_t hash = 0;
    };

    llvm::DenseMap<const clang::FileEntry*, Read> files;

private:
    clang::CompilerInstance* instance;

    DirectiveCache* cache;

    /// The entries handed to this scan, which it reads until it ends.
    std::vector<std::shared_ptr<const DirectiveCache::Entry>> held;
};

/// Collects the imports the preprocessor reaches, each with its offset in
/// the scanned file, and what it read (ScanResult::deps).
class Recorder : public clang::PPCallbacks {
public:
    Recorder(ScanResult& result, clang::Preprocessor& pp) :
        result(result), pp(pp), sources(pp.getSourceManager()) {}

    void LexedFileChanged(clang::FileID current,
                          LexedFileChangeReason reason,
                          clang::SrcMgr::CharacteristicKind,
                          clang::FileID,
                          clang::SourceLocation) override {
        if(reason == LexedFileChangeReason::EnterFile && current.isValid()) {
            entered.insert(current);
        }
    }

    void InclusionDirective(clang::SourceLocation location,
                            const clang::Token&,
                            llvm::StringRef name,
                            bool angled,
                            clang::CharSourceRange,
                            clang::OptionalFileEntryRef file,
                            llvm::StringRef,
                            llvm::StringRef,
                            const clang::Module*,
                            bool,
                            clang::SrcMgr::CharacteristicKind) override {
        if(!file) {
            look_in_vain(name, angled, location);
        }
    }

    void HasInclude(clang::SourceLocation location,
                    llvm::StringRef name,
                    bool angled,
                    clang::OptionalFileEntryRef file,
                    clang::SrcMgr::CharacteristicKind) override {
        if(file) {
            found.push_back(*file);
        } else {
            look_in_vain(name, angled, sources.getFileLoc(location));
        }
    }

    void moduleImport(clang::SourceLocation location,
                      clang::ModuleIdPath names,
                      const clang::Module*) override {
        std::string name;
        for(auto& part: names) {
            if(!name.empty()) {
                name += '.';
            }
            name += part.getIdentifierInfo()->getName();
        }
        result.modules.emplace_back(std::move(name));

        std::uint32_t offset = 0;
        for(auto loc = sources.getExpansionLoc(location); loc.isValid();
            loc = sources.getIncludeLoc(sources.getFileID(loc))) {
            if(sources.getFileID(loc) == sources.getMainFileID()) {
                // Clang's offsets: the scan's own preprocessor, whose offsets
                // count the mark the scanned file's text leaves out.
                offset = sources.getFileOffset(loc) -
                         vfs::bom_length(sources.getBufferData(sources.getMainFileID()));
                break;
            }
        }
        result.import_offsets.push_back(offset);
    }

    /// Fill ScanResult::deps once the scan ended: the files entered, by the
    /// bytes read, and the places looked at that still hold nothing. A file
    /// `getter` read for its directives is known already. When `omit_main` is
    /// set (the scanned file was overlaid from memory), it is left out.
    void finish(const DirectivesGetter& getter, bool omit_main) {
        auto& files = sources.getFileManager();
        llvm::StringSet<> seen;
        if(omit_main && getter.scanned) {
            seen.insert(input_path(files, *getter.scanned));
        }
        for(auto fid: entered) {
            auto entry = sources.getFileEntryRefForID(fid);
            if(!entry) {
                continue;
            }
            if(auto known = getter.files.find(&entry->getFileEntry());
               known != getter.files.end()) {
                if(seen.insert(known->second.path).second) {
                    result.deps.push_back({.path = known->second.path, .hash = known->second.hash});
                }
                continue;
            }
            auto path = input_path(files, *entry);
            if(!seen.insert(path).second) {
                continue;
            }
            auto buffer = sources.getBufferDataOrNone(fid);
            result.deps.push_back(
                {.path = std::move(path), .hash = buffer ? vfs::content_hash(*buffer) : 0});
        }
        // A file a check found was looked at, not read: it counts by what
        // the disk holds as the scan started.
        auto main_path =
            omit_main && getter.scanned ? input_path(files, *getter.scanned) : std::string();
        for(auto file: found) {
            auto path = input_path(files, file);
            if(path == main_path) {
                continue;
            }
            std::string accessed;
            auto try_name = [&](llvm::StringRef raw) {
                if(raw.empty() || !accessed.empty()) {
                    return;
                }
                llvm::SmallString<128> abs(raw);
                files.makeAbsolutePath(abs);
                if(!path::is_absolute(abs.str())) {
                    return;
                }
                auto spelled = Spelling::absolute(abs);
                if(llvm::StringRef(spelled) != path && llvm::StringRef(spelled.folded()) != path &&
                   fs::exists(spelled) && llvm::StringRef(CanonicalPath(spelled)) == path) {
                    accessed = spelled.str();
                }
            };
            try_name(file.getName());
            try_name(file.getFileEntry().tryGetRealPathName());
            if(seen.insert(path).second) {
                result.deps.push_back({.path = std::move(path), .accessed = std::move(accessed)});
            } else if(!accessed.empty()) {
                auto existing = ranges::find_if(result.deps, [&](const ReportedInput& dep) {
                    return !dep.absent && dep.path == path;
                });
                if(existing != result.deps.end() && existing->accessed.empty()) {
                    existing->accessed = std::move(accessed);
                } else if(ranges::none_of(result.deps, [&](const ReportedInput& dep) {
                              return !dep.absent && dep.path == path && dep.accessed == accessed;
                          })) {
                    std::uint64_t hash = existing != result.deps.end() ? existing->hash : 0;
                    result.deps.push_back(
                        {.path = std::move(path), .hash = hash, .accessed = std::move(accessed)});
                }
            }
        }
        for(auto& place: absent_places(absent)) {
            result.deps.push_back({.path = std::move(place), .absent = true});
        }
    }

private:
    void look_in_vain(llvm::StringRef name, bool angled, clang::SourceLocation location) {
        lookup_places(sources.getFileManager(),
                      pp.getHeaderSearchInfo(),
                      sources.getFileEntryRefForID(sources.getFileID(location)),
                      name,
                      angled,
                      [&](std::string place) { absent.insert(place); });
    }

private:
    ScanResult& result;

    clang::Preprocessor& pp;

    const clang::SourceManager& sources;

    llvm::SetVector<clang::FileID> entered;

    llvm::SmallVector<clang::FileEntryRef> found;

    llvm::StringSet<> absent;
};

/// The setup every preprocessor-driven scan shares: the instance from the
/// command (diagnostics ignored), the directives getter, the target, and
/// the scanned file entered through a preprocess-only action. `body` runs on
/// the entered preprocessor; the module declaration it reached is read
/// into `result` before the source file is ended.
void scan_with_preprocessor(
    DirectiveCache& cache,
    llvm::ArrayRef<const char*> arguments,
    llvm::StringRef directory,
    std::optional<llvm::StringRef> content,
    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> vfs,
    ScanResult& result,
    llvm::function_ref<
        void(clang::CompilerInstance&, clang::FrontendAction&, const DirectivesGetter&)> body) {
    if(!vfs) {
        vfs = new vfs::View();
    }

    clang::DiagnosticOptions diag_opts;
    auto diag_engine = clang::CompilerInstance::createDiagnostics(*vfs,
                                                                  diag_opts,
                                                                  new clang::IgnoringDiagConsumer(),
                                                                  true);
    auto invocation = create_compiler_invocation(arguments, directory, vfs, diag_engine);
    if(!invocation) {
        return;
    }

    auto instance = std::make_unique<clang::CompilerInstance>(std::move(invocation));
    auto* view = vfs::find_view(vfs.get());
    Spelling base_dir;
    if(!instance->getHeaderSearchOpts().VFSOverlayFiles.empty()) {
        llvm::StringRef wd = instance->getFileSystemOpts().WorkingDir;
        base_dir = !wd.empty()          ? Spelling::absolute(wd)
                   : !directory.empty() ? Spelling::absolute(directory)
                                        : Spelling::cwd();
        if(view) {
            for(auto& overlay: instance->getHeaderSearchOpts().VFSOverlayFiles) {
                view->watch_content(Spelling(overlay, base_dir));
            }
        }
    }
    instance->createDiagnostics(new clang::IgnoringDiagConsumer(), true);
    instance->getDiagnostics().setSuppressAllDiagnostics(true);
    instance->createVirtualFileSystem(vfs, nullptr);
    // An engaged content remaps the scanned file on top of any -ivfsoverlay.
    if(content.has_value()) {
        auto& inputs = instance->getFrontendOpts().Inputs;
        if(!inputs.empty()) {
            auto input = inputs[0].getFile();
            auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(
                instance->getVirtualFileSystemPtr());
            auto mem_fs = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
            mem_fs->addFile(input, 0, llvm::MemoryBuffer::getMemBufferCopy(*content, input));
            overlay->pushOverlay(std::move(mem_fs));
            instance->setVirtualFileSystem(std::move(overlay));
        }
    }
    instance->createFileManager();

    auto getter = std::make_unique<DirectivesGetter>(instance.get(), cache);
    auto& directives = *getter;
    instance->setDependencyDirectivesGetter(std::move(getter));

    if(!instance->createTarget()) {
        return;
    }

    auto action = std::make_unique<clang::PreprocessOnlyAction>();
    if(!action->BeginSourceFile(*instance, instance->getFrontendOpts().Inputs[0])) {
        return;
    }
    auto& sources = instance->getSourceManager();
    directives.scanned = sources.getFileEntryRefForID(sources.getMainFileID());

    body(*instance, *action, directives);

    // Record consumed -ivfsoverlay files and physical symlink aliases so
    // cached import scans invalidate when either moves.
    auto main_path = directives.scanned
                         ? input_path(instance->getFileManager(), *directives.scanned)
                         : std::string();
    llvm::StringSet<> seen_overlays;
    for(auto& overlay: instance->getHeaderSearchOpts().VFSOverlayFiles) {
        auto spelled = Spelling(overlay, base_dir);
        auto canonical = CanonicalPath(spelled);
        std::string key = canonical.str();
        if(!seen_overlays.insert(key).second) {
            continue;
        }
        if(auto hash = view ? view->watched_hash(spelled) : std::nullopt) {
            result.deps.push_back({.path = std::move(key), .hash = *hash});
        } else if(auto buf = instance->getVirtualFileSystem().getBufferForFile(spelled)) {
            result.deps.push_back(
                {.path = std::move(key), .hash = vfs::content_hash((*buf)->getBuffer())});
        } else {
            result.deps.push_back({.path = std::move(key), .absent = true});
        }
    }
    auto attach_alias = [&](llvm::StringRef accessed, llvm::StringRef canonical) {
        if(canonical.empty() || canonical == main_path) {
            return;
        }
        auto existing = ranges::find_if(result.deps, [&](const ReportedInput& dep) {
            return !dep.absent && dep.path == canonical;
        });
        if(existing != result.deps.end() && existing->accessed.empty()) {
            existing->accessed = accessed.str();
        } else if(ranges::none_of(result.deps, [&](const ReportedInput& dep) {
                      return !dep.absent && dep.path == canonical && dep.accessed == accessed;
                  })) {
            std::uint64_t hash = existing != result.deps.end() ? existing->hash : 0;
            result.deps.push_back(
                {.path = canonical.str(), .hash = hash, .accessed = accessed.str()});
        }
    };
    if(view) {
        for(auto& entry: view->opened_aliases()) {
            attach_alias(entry.first(), entry.second);
        }
    }

    auto& pp = instance->getPreprocessor();
    if(pp.isInNamedModule()) {
        result.module_name = pp.getNamedModuleName();
        result.is_interface_unit = pp.isInNamedInterfaceUnit();
    }

    action->EndSourceFile();
}

}  // namespace

std::shared_ptr<const DirectiveCache::Entry> DirectiveCache::directives(llvm::StringRef path,
                                                                        std::uint64_t hash,
                                                                        llvm::StringRef text) {
    {
        std::lock_guard lock(mutex);
        if(auto it = entries.find(path); it != entries.end() && it->second->hash == hash) {
            return it->second;
        }
    }
    auto entry = std::make_shared<Entry>();
    entry->hash = hash;
    if(clang::scanSourceForDependencyDirectives(text, entry->tokens, entry->directives)) {
        return nullptr;
    }
    std::lock_guard lock(mutex);
    entries[path] = entry;
    return entry;
}

std::shared_ptr<const ScanResult> QuickScanCache::scan_of(Fid fid,
                                                          std::uint64_t content_hash,
                                                          llvm::StringRef content) {
    auto [it, inserted] = results.try_emplace({fid, content_hash});
    if(inserted) {
        it->second = std::make_shared<const ScanResult>(scan_quick(content));
    }
    return it->second;
}

ScanResult scan_precise(DirectiveCache& cache,
                        llvm::ArrayRef<const char*> arguments,
                        llvm::StringRef directory,
                        std::optional<llvm::StringRef> content,
                        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> vfs) {
    ScanResult result;
    scan_with_preprocessor(cache,
                           arguments,
                           directory,
                           content,
                           std::move(vfs),
                           result,
                           [&](clang::CompilerInstance& instance,
                               clang::FrontendAction& action,
                               const DirectivesGetter& getter) {
                               auto& pp = instance.getPreprocessor();
                               auto recorder = std::make_unique<Recorder>(result, pp);
                               auto& recording = *recorder;
                               pp.addPPCallbacks(std::move(recorder));
                               if(auto error = action.Execute()) {
                                   llvm::consumeError(std::move(error));
                               }
                               recording.finish(getter, content.has_value());
                           });
    return result;
}

std::string input_path(clang::FileManager& files, clang::FileEntryRef entry) {
    llvm::SmallString<128> spelled(entry.getName());
    files.makeAbsolutePath(spelled);
    // An -ivfsoverlay can name a file by a path only the overlay knows;
    // the file read is the one it redirects to (typically wrapped inside an
    // OverlayFileSystem by createVFSFromCompilerInvocation).
    if(auto& vfs = files.getVirtualFileSystem(); llvm::isa<llvm::vfs::RedirectingFileSystem>(vfs) ||
                                                 llvm::isa<llvm::vfs::OverlayFileSystem>(vfs)) {
        llvm::SmallString<128> redirected;
        if(!vfs.getRealPath(spelled, redirected)) {
            spelled = redirected;
        }
    }
    return CanonicalPath(Spelling::absolute(spelled)).str();
}

void lookup_places(clang::FileManager& files,
                   clang::HeaderSearch& search,
                   clang::OptionalFileEntryRef includer,
                   llvm::StringRef name,
                   bool angled,
                   llvm::function_ref<void(std::string)> visit) {
    auto add = [&](llvm::StringRef directory) {
        llvm::SmallString<256> candidate(directory);
        path::push(candidate, name);
        files.makeAbsolutePath(candidate);
        visit(Spelling::absolute(candidate).str());
    };
    if(path::is_absolute(name)) {
        visit(Spelling::absolute(name).str());
        return;
    }
    if(!angled && includer) {
        add(includer->getDir().getName());
    }
    for(auto it = angled ? search.angled_dir_begin() : search.quoted_dir_begin();
        it != search.search_dir_end();
        ++it) {
        // FIXME: header maps and framework directories have no plain directory:
        // a failed lookup through them records no absent input, so a header
        // created there later goes unnoticed.
        if(auto directory = it->getDirRef()) {
            add(directory->getName());
        }
    }
    // clang leaves a search directory that does not exist out of the
    // search, where a build run later may generate headers.
    auto& options = search.getHeaderSearchOpts();
    llvm::StringRef sysroot = options.Sysroot;
    for(auto& entry: options.UserEntries) {
        if(entry.IsFramework || (angled && entry.Group == clang::frontend::Quoted)) {
            continue;
        }
        llvm::SmallString<256> directory;
        if(!entry.IgnoreSysRoot && !sysroot.empty() && sysroot != "/" &&
           path::is_absolute(entry.Path)) {
            directory = sysroot;
        }
        directory += entry.Path;
        if(!files.getOptionalDirectoryRef(directory) && !files.getOptionalFileRef(directory)) {
            add(directory);
        }
    }
}

std::vector<std::string> absent_places(const llvm::StringSet<>& looked) {
    std::vector<std::string> absent;
    for(auto& entry: looked) {
        // The candidates over-approximate where a lookup looked (an
        // `#include_next` does not start at the first directory, a lookup
        // also fails on a directory of that name): only a place holding
        // nothing is absent.
        // FIXME: a header generated here while the compile ran, after its lookup
        // failed, is filtered out too, and its creation is never seen.
        if(!fs::exists(entry.getKey())) {
            absent.emplace_back(entry.getKey());
        }
    }
    ranges::sort(absent);
    return absent;
}

ScanResult scan_module_decl(DirectiveCache& cache,
                            llvm::ArrayRef<const char*> arguments,
                            llvm::StringRef directory,
                            std::optional<llvm::StringRef> content,
                            llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> vfs) {
    ScanResult result;
    scan_with_preprocessor(
        cache,
        arguments,
        directory,
        content,
        std::move(vfs),
        result,
        [](clang::CompilerInstance& instance, clang::FrontendAction&, const DirectivesGetter&) {
            // Instead of Execute(), which processes the
            // entire file, lex and stop as soon as the
            // module declaration is found.
            auto& pp = instance.getPreprocessor();
            pp.EnterMainSourceFile();
            clang::Token tok;
            do {
                pp.Lex(tok);
            } while(!pp.isInNamedModule() && tok.isNot(clang::tok::eof));
        });
    return result;
}

}  // namespace clice
