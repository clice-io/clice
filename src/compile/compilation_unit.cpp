module clice;

import :compile.compilation;
import :compile.tokens;
import :syntax.lexical_scan;
import :syntax.preamble;
import :syntax.scan;
import :syntax.source_text;
import :vfs.file_system;
import :vfs.path;

namespace clice {

bool CompilationUnit::fatal_error() {
    return fatal;
}

bool CompilationUnit::has_output() {
    return output_ready;
}

auto CompilationUnit::file_id(clang::FileEntryRef entry) -> clang::FileID {
    if(auto it = file_ids.find(&entry.getFileEntry()); it != file_ids.end()) {
        return it->second;
    }
    auto fid = SM().translateFile(entry);
    if(fid.isValid()) {
        file_ids.try_emplace(&entry.getFileEntry(), fid);
    }
    return fid;
}

auto CompilationUnit::file_id(llvm::StringRef file) -> clang::FileID {
    if(auto entry = SM().getFileManager().getOptionalFileRef(file)) {
        return file_id(*entry);
    }
    return clang::FileID();
}

auto CompilationUnit::file_id(clang::SourceLocation location) -> clang::FileID {
    return SM().getFileID(location);
}

auto CompilationUnit::decompose(clang::SourceLocation location) -> FileOffset {
    auto [fid, offset] = SM().getDecomposedLoc(location);
    // A place in the mark itself is the text's start: a fix-it inserting at
    // the start of a file names the start of its buffer.
    offset -= std::min(offset, bom_length(fid));
    // What the PCH read of the focus file — the preamble's macros, a global
    // module fragment's declarations — lies in its copy of the file, at the
    // offsets the buffer has.
    if(fid.isValid() && fid == SM().getPreambleFileID()) {
        fid = SM().getMainFileID();
    }
    if(params.kind == CompilationKind::Completion && fid == SM().getMainFileID() &&
       offset > params.completion.offset) {
        offset -= 1;
    }
    return {fid, offset};
}

auto CompilationUnit::written_at(clang::SourceLocation location) -> FileOffset {
    return decompose(SM().getSpellingLoc(location));
}

auto CompilationUnit::seen_at(clang::SourceLocation location) -> FileOffset {
    return decompose(SM().getFileLoc(location));
}

auto CompilationUnit::produced_at(clang::SourceLocation location) -> FileOffset {
    return decompose(SM().getExpansionLoc(location));
}

auto CompilationUnit::split_half(clang::SourceLocation location) -> std::optional<FileRange> {
    if(!location.isMacroID()) {
        return std::nullopt;
    }
    auto range = SM().getExpansionRange(location);
    if(range.isTokenRange()) {
        return std::nullopt;
    }
    auto begin = decompose(range.getBegin());
    auto end = decompose(range.getEnd());
    return FileRange{
        begin.file,
        {begin.offset, end.offset}
    };
}

auto CompilationUnit::written_range(clang::SourceRange range) -> std::optional<FileRange> {
    if(range.isInvalid()) {
        return std::nullopt;
    }
    auto& SM = this->SM();
    if(auto half = split_half(range.getEnd())) {
        if(range.getBegin() == range.getEnd()) {
            return half;
        }
        // Up to the whole `>>`, then back to its first half.
        auto whole =
            written_range({range.getBegin(), SM.getExpansionRange(range.getEnd()).getBegin()});
        if(!whole || whole->file != half->file) {
            return std::nullopt;
        }
        return FileRange{
            half->file,
            {whole->range.begin, half->range.end}
        };
    }

    auto focus = SM.getMainFileID();
    if(range.getBegin().isFileID() && range.getEnd().isFileID()) {
        auto begin = decompose(range.getBegin());
        auto end = decompose(range.getEnd());
        if(begin.file != end.file) {
            return std::nullopt;
        }
        // Invalid code can end a range at the eof, which the tokens leave
        // out: an unclosed block ends at its last token.
        bool at_eof = collected_tokens && !collected_tokens->expanded().empty() &&
                      range.getEnd() == collected_tokens->expanded().back().location();
        if(!at_eof) {
            return FileRange{
                begin.file,
                {begin.offset, end.offset + token_length(range.getEnd())}
            };
        }
    }

    // Macros are mapped through the tokens the parse saw: only those of
    // the focus file are collected.
    if(collected_tokens && SM.getFileID(SM.getExpansionLoc(range.getBegin())) == focus) {
        auto spelled = collected_tokens->spelled_for(range);
        if(spelled.empty()) {
            return std::nullopt;
        }
        return FileRange{
            focus,
            {spelled.front().range.begin, spelled.back().range.end}
        };
    }

    auto chars = clang::Lexer::makeFileCharRange(clang::CharSourceRange::getTokenRange(range),
                                                 SM,
                                                 lang_options());
    if(chars.isInvalid()) {
        return std::nullopt;
    }
    auto begin = decompose(chars.getBegin());
    auto end = decompose(chars.getEnd());
    return FileRange{
        begin.file,
        {begin.offset, end.offset}
    };
}

auto CompilationUnit::written_range(clang::CharSourceRange range) -> std::optional<FileRange> {
    if(range.isTokenRange()) {
        return written_range(range.getAsRange());
    }
    auto chars = clang::Lexer::makeFileCharRange(range, SM(), lang_options());
    if(chars.isInvalid()) {
        return std::nullopt;
    }
    auto begin = decompose(chars.getBegin());
    auto end = decompose(chars.getEnd());
    return FileRange{
        begin.file,
        {begin.offset, end.offset}
    };
}

auto CompilationUnit::produced_range(clang::SourceRange range) -> FileRange {
    auto& SM = this->SM();
    auto begin = decompose(SM.getExpansionLoc(range.getBegin()));
    auto last = SM.getExpansionRange(range.getEnd());
    auto end = decompose(last.getEnd());
    auto text = static_cast<std::uint32_t>(file_content(begin.file).size());
    if(end.file != begin.file) {
        return {
            begin.file,
            {begin.offset, text}
        };
    }
    // A scope left open in a header compiled in its includer's context
    // ends past its text, after the includer's remainder.
    auto stop = end.offset + (last.isTokenRange() ? token_length(last.getEnd()) : 0);
    return {
        begin.file,
        {begin.offset, std::min(stop, text)}
    };
}

auto CompilationUnit::seen_name(clang::SourceRange name) -> SeenName {
    auto& SM = this->SM();
    auto begin = SM.getFileLoc(name.getBegin());
    SeenName seen{
        .range = begin,
        .written = begin == SM.getSpellingLoc(name.getBegin()),
    };
    auto end = SM.getFileLoc(name.getEnd());
    if(seen.written && end == SM.getSpellingLoc(name.getEnd()) &&
       SM.getFileID(end) == SM.getFileID(begin) &&
       SM.getFileOffset(begin) <= SM.getFileOffset(end)) {
        seen.range.setEnd(end);
    }
    return seen;
}

auto CompilationUnit::written_location(clang::SourceLocation location) -> clang::SourceLocation {
    return SM().getSpellingLoc(location);
}

auto CompilationUnit::seen_location(clang::SourceLocation location) -> clang::SourceLocation {
    return SM().getFileLoc(location);
}

auto CompilationUnit::produced_bounds(clang::SourceRange range) -> clang::SourceRange {
    return SM().getExpansionRange(range).getAsRange();
}

bool CompilationUnit::before(clang::SourceLocation a, clang::SourceLocation b) {
    return SM().isBeforeInTranslationUnit(a, b);
}

bool CompilationUnit::concatenated(clang::SourceLocation location) {
    return SM().isWrittenInScratchSpace(SM().getSpellingLoc(location));
}

auto CompilationUnit::expansion_level(clang::SourceLocation location) -> ExpansionLevel {
    assert(location.isMacroID() && "a location a macro produced");
    auto& SM = this->SM();
    const auto& expansion = SM.getSLocEntry(SM.getFileID(location)).getExpansion();
    return {
        .spelling = SM.getImmediateSpellingLoc(location),
        .start = expansion.getExpansionLocStart(),
        .argument = expansion.isMacroArgExpansion(),
    };
}

auto CompilationUnit::focus_file() -> FocusFile {
    return FocusFile(*this);
}

auto CompilationUnit::file_path(clang::FileEntryRef entry) -> llvm::StringRef {
    if(auto* found = origin(entry)) {
        return found->source;
    }
    return entry_path(entry);
}

auto CompilationUnit::entry_path(clang::FileEntryRef entry) -> llvm::StringRef {
    if(auto it = path_cache.find(entry); it != path_cache.end()) {
        return it->second;
    }

    /// Absolutized against the compile's working directory, then named by
    /// the identity the master interns: symlinked spellings of a file
    /// collapse into one path here. Clang reads hardlinked spellings as one
    /// file entry, which the FileEntryRef key does not tell apart: the
    /// first names them all, and the dependency set misses the others. A
    /// file only memory holds (a header context's fragment) is named like
    /// a missing one, through its directory.
    auto path = input_path(SM().getFileManager(), entry);
    auto [it, inserted] = path_cache.try_emplace(entry, llvm::StringSaver(path_storage).save(path));
    assert(inserted && "File path already exists");
    return it->second;
}

auto CompilationUnit::file_path(clang::FileID fid) -> llvm::StringRef {
    assert(fid.isValid() && "file_path: invalid fid");

    if(auto* found = origin(fid)) {
        return found->source;
    }
    auto entry = SM().getFileEntryRefForID(fid);
    assert(entry && "file_path: fid has no backing file entry, check is_builtin_file first");
    if(!entry) {
        /// Callers violating the contract get a degraded result in release
        /// builds; the worker must not crash on it.
        return {};
    }

    return entry_path(*entry);
}

auto CompilationUnit::file_spelled_path(clang::FileID fid) -> std::string {
    assert(fid.isValid() && "file_spelled_path: invalid fid");
    if(auto* found = origin(fid)) {
        return found->source;
    }
    auto entry = SM().getFileEntryRefForID(fid);
    if(!entry) {
        return {};
    }
    llvm::SmallString<128> reached(entry->getName());
    SM().getFileManager().makeAbsolutePath(reached);
    if(!path::is_absolute(reached.str())) {
        return file_path(fid).str();
    }
    return Spelling::absolute(reached).str();
}

std::vector<ReportedInput> CompilationUnit::vfs_overlays() {
    std::vector<ReportedInput> result;
    if(!instance || instance->getHeaderSearchOpts().VFSOverlayFiles.empty()) {
        return result;
    }
    auto* view = vfs::find_view(params.input.vfs.get());
    llvm::StringRef wd = instance->getFileSystemOpts().WorkingDir;
    auto dir = !wd.empty()                       ? Spelling::absolute(wd)
               : !params.input.directory.empty() ? Spelling::absolute(params.input.directory)
                                                 : Spelling::cwd();
    llvm::StringSet<> seen;
    for(auto& overlay: instance->getHeaderSearchOpts().VFSOverlayFiles) {
        auto spelled = Spelling(overlay, dir);
        auto canonical = CanonicalPath(spelled);
        std::string key = canonical.str();
        if(!seen.insert(key).second) {
            continue;
        }
        if(auto hash = view ? view->watched_hash(spelled) : std::nullopt) {
            result.push_back({.path = std::move(key), .hash = *hash});
        } else if(auto buf = instance->getVirtualFileSystem().getBufferForFile(spelled)) {
            result.push_back(
                {.path = std::move(key), .hash = vfs::content_hash((*buf)->getBuffer())});
        } else {
            result.push_back({.path = std::move(key), .absent = true});
        }
    }
    return result;
}

std::vector<std::pair<std::string, std::string>> CompilationUnit::physical_aliases() {
    std::vector<std::pair<std::string, std::string>> result;
    if(!completed()) {
        return result;
    }
    auto focus = file_path(focus_file().file());
    if(auto* view = vfs::find_view(params.input.vfs.get())) {
        for(auto& entry: view->opened_aliases()) {
            if(entry.second != focus) {
                result.emplace_back(entry.first().str(), entry.second);
            }
        }
    }
    // `__has_include` opens no file (status-only) so vfs::View::open never
    // sees it; inspect its FileEntryRef directly.
    auto& fm = SM().getFileManager();
    auto try_record = [&](llvm::StringRef raw, llvm::StringRef canonical) {
        if(raw.empty()) {
            return;
        }
        llvm::SmallString<128> abs(raw);
        fm.makeAbsolutePath(abs);
        if(!path::is_absolute(abs.str())) {
            return;
        }
        auto spelled = Spelling::absolute(abs);
        if(llvm::StringRef(spelled) != canonical &&
           llvm::StringRef(spelled.folded()) != canonical && fs::exists(spelled) &&
           llvm::StringRef(CanonicalPath(spelled)) == canonical) {
            result.emplace_back(spelled.str(), canonical.str());
        }
    };
    for(auto& [fid, directive]: directives()) {
        for(auto& has_include: directive.has_includes) {
            if(!has_include.file || origin(*has_include.file)) {
                continue;
            }
            auto canonical = file_path(*has_include.file);
            if(canonical.empty() || canonical == focus) {
                continue;
            }
            try_record(has_include.file->getName(), canonical);
            try_record(has_include.file->getFileEntry().tryGetRealPathName(), canonical);
        }
    }
    ranges::sort(result);
    result.erase(ranges::unique(result).begin(), result.end());
    return result;
}

auto CompilationUnit::project_root() -> llvm::StringRef {
    return params.input.project_root;
}

auto CompilationUnit::file_text(clang::FileID fid) -> SourceText& {
    auto& text = texts[fid];
    if(!text) {
        auto content = SM().getBufferData(fid);
        if(auto& focus = params.input.focus; fid == SM().getMainFileID()) {
            assert((!focus.empty() || params.kind != CompilationKind::Completion) &&
                   "a completion serves the focus file's text");
            if(!focus.empty()) {
                content = params.input.buffers.find(focus)->second;
            }
        }
        text = std::make_unique<SourceText>(content, lang_options(), keywords());
    }
    return *text;
}

auto CompilationUnit::file_content(clang::FileID fid) -> llvm::StringRef {
    return file_text(fid).text();
}

auto CompilationUnit::positions(clang::FileID fid) -> PositionMap {
    return file_text(fid).positions();
}

auto CompilationUnit::loaded_file_bytes(clang::FileID fid) -> std::optional<llvm::StringRef> {
    return SM().getBufferDataIfLoaded(fid);
}

auto CompilationUnit::lexical(clang::FileID fid) -> const LexicalInfo& {
    return file_text(fid).lexical();
}

auto CompilationUnit::comments(clang::FileID fid) -> llvm::ArrayRef<LexicalInfo::Comment> {
    // Every feature reads the focus file's lexical scan anyway.
    if(fid == SM().getMainFileID()) {
        return lexical(fid).comments;
    }
    return file_text(fid).comments();
}

bool CompilationUnit::is_builtin_file(clang::FileID fid) {
    if(!SM().getFileEntryRefForID(fid)) {
        if(auto buffer = SM().getBufferOrNone(fid)) {
            auto name = buffer->getBufferIdentifier();
            return name == "<built-in>" || name == "<scratch space>";
        }
    }

    return false;
}

auto CompilationUnit::include_location(clang::FileID fid) -> clang::SourceLocation {
    return SM().getIncludeLoc(fid);
}

bool CompilationUnit::imported(clang::FileID fid) {
    return SM().getModuleImportLoc(SM().getLocForStartOfFile(fid)).first.isValid();
}

const SynthesizedOrigin* CompilationUnit::origin(clang::FileEntryRef entry) {
    if(!borrows_context()) {
        return nullptr;
    }
    auto it = params.input.synthesized.find(entry_path(entry));
    return it != params.input.synthesized.end() ? &it->second : nullptr;
}

const SynthesizedOrigin* CompilationUnit::origin(clang::FileID fid) {
    if(!borrows_context()) {
        return nullptr;
    }
    auto [it, inserted] = origins.try_emplace(fid);
    if(inserted) {
        if(auto entry = SM().getFileEntryRefForID(fid)) {
            it->second = origin(*entry);
        }
    }
    return it->second;
}

bool CompilationUnit::synthesized(clang::FileID fid) {
    return origin(fid) != nullptr;
}

bool CompilationUnit::borrows_context() {
    return !params.input.synthesized.empty();
}

auto CompilationUnit::source_of(FileOffset position) -> std::optional<SourceOffset> {
    auto [fid, offset] = position;
    auto* found = origin(fid);
    if(!found) {
        return SourceOffset{.path = file_path(fid), .offset = offset};
    }
    auto run = ranges::upper_bound(found->runs, offset, {}, &SourceRun::offset);
    if(run == found->runs.begin()) {
        return std::nullopt;
    }
    run = std::prev(run);
    if(offset - run->offset > run->length) {
        return std::nullopt;
    }
    return SourceOffset{.path = found->source,
                        .offset = run->source_offset + (offset - run->offset)};
}

const EncodingMap* CompilationUnit::focus_encoding_map() {
    if(!encoding_checked) {
        encoding_checked = true;
        bool remapped = !params.input.focus.empty() || params.kind == CompilationKind::Preamble;
        auto focus_fid = focus_file().file();
        if(remapped && focus_fid.isValid() && !origin(focus_fid) && params.input.vfs) {
            auto utf8 = focus_file().content();
            bool non_ascii = ranges::any_of(utf8, [](char ch) {
                return static_cast<unsigned char>(ch) >= 0x80;
            });
            if(non_ascii || params.kind == CompilationKind::Preamble) {
                auto disk_path = !params.input.focus.empty() ? llvm::StringRef(params.input.focus)
                                                             : file_path(focus_fid);
                if(auto disk = params.input.vfs->getBufferForFile(disk_path);
                   disk && (*disk)->getBuffer() != focus_file().text().bytes()) {
                    encoding_map = EncodingMap::build(vfs::without_bom((*disk)->getBuffer()), utf8);
                }
            }
        }
    }
    return encoding_map ? &*encoding_map : nullptr;
}

auto CompilationUnit::identity_place(FileOffset position) -> std::optional<IdentityPlace> {
    auto source = source_of(position);
    if(!source) {
        return std::nullopt;
    }
    if(!origin(position.file) && focus_file().contains(position.file)) {
        if(auto* map = focus_encoding_map()) {
            if(auto mapped = map->disk_offset(source->offset)) {
                return IdentityPlace{.path = source->path, .offset = *mapped, .mapped = true};
            }
            return IdentityPlace{.path = source->path, .offset = source->offset, .mapped = false};
        }
    }
    return IdentityPlace{.path = source->path, .offset = source->offset, .mapped = true};
}

bool CompilationUnit::in_system_header(clang::SourceLocation location) {
    auto& SM = this->SM();
    if(!lang_options().IsHeaderFile ||
       !focus_file().contains(SM.getFileID(SM.getExpansionLoc(location)))) {
        return SM.isInSystemHeader(location);
    }
    if(!focus_in_system_directory) {
        auto& search = instance->getPreprocessor().getHeaderSearchInfo();
        llvm::DenseMap<const clang::DirectoryEntry*, bool> directories;
        for(auto& lookup: search.search_dir_range()) {
            auto dir = lookup.isFramework() ? lookup.getFrameworkDirRef() : lookup.getDirRef();
            if(dir) {
                directories.try_emplace(&dir->getDirEntry(), lookup.isSystemHeaderDirectory());
            }
        }
        focus_in_system_directory = false;
        auto& files = SM.getFileManager();
        for(auto dir = path::parent(file_path(focus_file().file())); !dir.empty();
            dir = path::parent(dir)) {
            auto entry = files.getOptionalDirectoryRef(dir);
            if(auto it = entry ? directories.find(&entry->getDirEntry()) : directories.end();
               it != directories.end()) {
                focus_in_system_directory = it->second;
                break;
            }
        }
    }
    return *focus_in_system_directory;
}

bool CompilationUnit::in_library(clang::SourceLocation location) {
    return SM().isInSystemHeader(location);
}

bool CompilationUnit::from_context(clang::FileID fid) {
    if(!borrows_context()) {
        return false;
    }
    auto [it, inserted] = context_files.try_emplace(fid);
    if(!inserted) {
        return it->second;
    }
    bool result = synthesized(fid);
    if(!result) {
        auto include = include_location(fid);
        result = include.isValid() && from_context(file_id(include));
    }
    // The recursion may have grown the map: store through a fresh lookup.
    context_files[fid] = result;
    return result;
}

bool CompilationUnit::in_preamble(clang::FileID fid) {
    auto [it, inserted] = preamble_files.try_emplace(fid);
    if(!inserted) {
        return it->second;
    }
    // The focus file and the built-in buffers are entered by no include.
    bool result = false;
    if(auto include = include_location(fid); include.isValid()) {
        auto includer = file_id(include);
        if(focus_file().contains(includer)) {
            if(!preamble_end) {
                auto content = focus_file().content();
                if(params.kind == CompilationKind::Preamble ||
                   params.kind == CompilationKind::PrecompiledHeader) {
                    preamble_end = content.size();
                } else if(!params.input.forced_includes.empty()) {
                    preamble_end = 0;
                } else {
                    preamble_end = finished_preamble_bound(content, preamble_bound(content));
                }
            }
            result = decompose(include).offset < *preamble_end;
        } else if(is_builtin_file(includer)) {
            auto path = entry_path(*SM().getFileEntryRefForID(fid));
            result = ranges::none_of(params.input.forced_includes, [&](const std::string& forced) {
                return CanonicalPath(Spelling::absolute(forced)).str() == path;
            });
        } else {
            result = in_preamble(includer);
        }
    }
    // The recursion may have grown the map: store through a fresh lookup.
    preamble_files[fid] = result;
    return result;
}

auto CompilationUnit::body_rule(clang::FileID fid) -> const BodyRule& {
    auto [it, inserted] = body_rules.try_emplace(fid);
    // A buffer clang makes up (<built-in>, <command line>) holds no body a
    // rule names.
    if(!inserted || fid.isInvalid() || !SM().getFileEntryRefForID(fid)) {
        return it->second;
    }
    auto& rules = params.function_bodies.rules;
    if(!body_globs) {
        // The master compiled every pattern once: one that does not compile
        // here matches nothing, as there.
        auto& globs = body_globs.emplace();
        for(auto& rule: rules) {
            auto& compiled = globs.emplace_back();
            for(auto& pattern: rule.patterns) {
                if(auto glob = kotatsu::GlobPattern::create(pattern)) {
                    compiled.push_back(std::move(*glob));
                }
            }
        }
    }
    llvm::SmallString<128> reached(SM().getFileEntryRefForID(fid)->getName());
    SM().getFileManager().makeAbsolutePath(reached);
    auto path = RulePath::input(file_path(fid), Spelling::absolute(reached));
    auto names = path.names();
    BodyRule found;
    for(auto [rule, globs]: views::zip(rules, *body_globs)) {
        if(!rule.patterns.empty() && ranges::none_of(globs, [&](const kotatsu::GlobPattern& glob) {
               return ranges::any_of(names, [&](llvm::StringRef name) { return glob.match(name); });
           })) {
            continue;
        }
        found.skip = found.skip ? found.skip : rule.skip;
        found.index = found.index ? found.index : rule.index;
    }
    // The lookups above may have grown the map.
    return body_rules[fid] = found;
}

std::optional<bool> CompilationUnit::skips_bodies(clang::FileID fid) {
    // A precompiled header or a module's interface is built for the files
    // reading it, not as its focus file's own compile.
    bool serves_readers =
        kind() == CompilationKind::PrecompiledHeader || kind() == CompilationKind::ModuleInterface;
    if(fid == focus_file().file() && !serves_readers) {
        return std::nullopt;
    }
    return body_rule(fid).skip;
}

bool CompilationUnit::indexes_bodies(clang::SourceLocation location) {
    auto fid = file_id(SM().getExpansionLoc(location));
    bool focus = focus_file().contains(fid);
    if(focus && kind() == CompilationKind::Content) {
        return true;
    }
    auto& rule = body_rule(fid);
    if(rule.skip.value_or(false)) {
        return false;
    }
    return rule.index.value_or(focus || !in_library(location));
}

bool CompilationUnit::encloses_focus_file(const clang::Decl* decl) {
    auto& SM = this->SM();
    auto start = SM.getLocForStartOfFile(SM.getMainFileID());
    // A scope left open at the end of the unit has no end.
    auto end = SM.getExpansionLoc(decl->getEndLoc());
    return SM.isBeforeInTranslationUnit(SM.getExpansionLoc(decl->getBeginLoc()), start) &&
           (end.isInvalid() || SM.isBeforeInTranslationUnit(start, end));
}

auto CompilationUnit::presumed_location(clang::SourceLocation location) -> clang::PresumedLoc {
    return SM().getPresumedLoc(location, false);
}

auto CompilationUnit::decompose(clang::FileID fid, std::uint32_t offset) -> FileOffset {
    return decompose(SM().getComposedLoc(fid, offset));
}

auto CompilationUnit::create_location(clang::FileID fid, std::uint32_t offset)
    -> clang::SourceLocation {
    if(params.kind == CompilationKind::Completion && fid == SM().getMainFileID() &&
       offset > params.completion.offset) {
        offset += 1;
    }
    return SM().getComposedLoc(fid, offset + bom_length(fid));
}

auto CompilationUnit::bom_length(clang::FileID fid) -> std::uint32_t {
    if(fid.isInvalid()) {
        return 0;
    }
    auto [it, inserted] = bom_lengths.try_emplace(fid, 0);
    if(!inserted) {
        return it->second;
    }
    auto buffer = SM().getBufferDataIfLoaded(fid);
    if(!buffer && fid != SM().getMainFileID() && SM().getFileEntryRefForID(fid)) {
        // A PCH or a module holds the file, which this compile never read:
        // its build read the bytes the disk holds, and loading them here
        // would make them read (loaded_file_bytes), unless the disk does
        // not answer.
        if(auto has_bom = vfs::starts_with_bom(file_path(fid))) {
            it->second = *has_bom ? vfs::byte_order_mark.size() : 0;
            return it->second;
        }
    }
    if(!buffer) {
        buffer = SM().getBufferDataOrNone(fid);
    }
    if(buffer) {
        it->second = vfs::bom_length(*buffer);
    }
    return it->second;
}

auto FocusFile::file() -> clang::FileID {
    return unit.SM().getMainFileID();
}

bool FocusFile::contains(clang::FileID fid) {
    return fid == file() || (fid.isValid() && fid == unit.SM().getPreambleFileID());
}

bool FocusFile::parsed_by_pch(clang::SourceLocation location) {
    auto& SM = unit.SM();
    auto preamble = SM.getPreambleFileID();
    return preamble.isValid() && SM.isInFileID(SM.getFileLoc(location), preamble);
}

auto FocusFile::text() -> SourceText& {
    return unit.file_text(file());
}

auto FocusFile::content() -> llvm::StringRef {
    return unit.file_content(file());
}

auto FocusFile::positions() -> PositionMap {
    return text().positions();
}

auto FocusFile::tokens() -> const TokenMap& {
    assert(unit.collected_tokens && "only a Content compile collects tokens");
    return *unit.collected_tokens;
}

auto FocusFile::lexical() -> const LexicalInfo& {
    return unit.lexical(file());
}

auto FocusFile::kind(const Token& token) -> TokenKind {
    return unit.file_text(file()).kind(token);
}

auto FocusFile::location(std::uint32_t offset) -> clang::SourceLocation {
    return unit.create_location(file(), offset);
}

auto FocusFile::offset(clang::SourceLocation location) -> std::optional<std::uint32_t> {
    auto seen = unit.seen_at(location);
    if(!contains(seen.file)) {
        return std::nullopt;
    }
    return seen.offset;
}

auto FocusFile::written_offset(clang::SourceLocation location) -> std::optional<std::uint32_t> {
    auto written = unit.written_at(location);
    if(!contains(written.file)) {
        return std::nullopt;
    }
    return written.offset;
}

auto FocusFile::macro_invocations() -> std::vector<clang::SourceLocation> {
    auto& SM = unit.SM();
    std::vector<clang::SourceLocation> invocations;
    for(unsigned i = 0; i < SM.local_sloc_entry_size(); i += 1) {
        const auto& entry = SM.getLocalSLocEntry(i);
        if(!entry.isExpansion() || entry.getExpansion().isMacroArgExpansion() ||
           !contains(SM.getFileID(entry.getExpansion().getSpellingLoc()))) {
            continue;
        }
        invocations.push_back(SM.getExpansionLoc(entry.getExpansion().getExpansionLocStart()));
    }
    ranges::sort(invocations, [&](clang::SourceLocation left, clang::SourceLocation right) {
        return SM.isBeforeInTranslationUnit(left, right);
    });
    invocations.erase(ranges::unique(invocations).begin(), invocations.end());
    return invocations;
}

auto FocusFile::written_range(clang::SourceRange range) -> std::optional<LocalSourceRange> {
    auto written = unit.written_range(range);
    if(!written || !contains(written->file)) {
        return std::nullopt;
    }
    return written->range;
}

auto FocusFile::produced_range(clang::SourceRange range) -> std::optional<LocalSourceRange> {
    auto produced = unit.produced_range(range);
    if(!contains(produced.file)) {
        return std::nullopt;
    }
    return produced.range;
}

auto CompilationUnit::token_length(clang::SourceLocation location) -> std::uint32_t {
    return clang::Lexer::MeasureTokenLength(location, SM(), instance->getLangOpts());
}

auto CompilationUnit::token_spelling(clang::SourceLocation location) -> std::string {
    llvm::SmallString<64> buffer;
    return clang::Lexer::getSpelling(SM().getSpellingLoc(location),
                                     buffer,
                                     SM(),
                                     instance->getLangOpts())
        .str();
}

auto CompilationUnit::identity_spelling(const clang::Token& token) -> std::string {
    auto location = token.getLocation();
    auto* map = focus_encoding_map();
    if(!map || location.isInvalid()) {
        return token_spelling(location);
    }
    auto spelling_loc = SM().getSpellingLoc(location);
    auto position = decompose(spelling_loc);
    if(!focus_file().contains(position.file)) {
        return token_spelling(location);
    }
    auto length = token_length(spelling_loc);
    auto disk = map->disk_slice(position.offset, position.offset + length, focus_file().content());
    if(!disk) {
        return token_spelling(location);
    }
    clang::Lexer lexer(clang::SourceLocation(),
                       lang_options(),
                       disk->data(),
                       disk->data(),
                       disk->data() + disk->size());
    clang::Token lexed;
    lexer.LexFromRawLexer(lexed);
    if(lexed.is(clang::tok::eof) || lexed.getLength() != disk->size()) {
        return token_spelling(location);
    }
    bool kind_matches = lexed.getKind() == token.getKind() ||
                        (token.isAnyIdentifier() && lexed.is(clang::tok::raw_identifier));
    if(!kind_matches) {
        return token_spelling(location);
    }
    if(!lexed.needsCleaning()) {
        return std::move(*disk);
    }
    std::string cleaned;
    cleaned.reserve(disk->size());
    const char* ptr = disk->data();
    const char* end = ptr + disk->size();
    while(ptr < end) {
        auto [ch, size] = clang::Lexer::getCharAndSizeNoWarn(ptr, lang_options());
        if(size == 0) {
            break;
        }
        cleaned.push_back(ch);
        ptr += size;
    }
    return cleaned;
}

auto CompilationUnit::next_token(clang::SourceLocation location) -> std::optional<clang::Token> {
    return clang::Lexer::findNextToken(location, SM(), instance->getLangOpts());
}

auto CompilationUnit::previous_token(clang::SourceLocation location)
    -> std::optional<clang::Token> {
    return clang::Lexer::findPreviousToken(location,
                                           SM(),
                                           instance->getLangOpts(),
                                           /*IncludeComments=*/false);
}

bool CompilationUnit::is_named_module() {
    return instance->getPreprocessor().isInNamedModule();
}

auto CompilationUnit::module_name() -> llvm::StringRef {
    return instance->getPreprocessor().getNamedModuleName();
}

bool CompilationUnit::defines_module() {
    auto& pp = instance->getPreprocessor();
    return pp.isInNamedModule() && !pp.isInImplementationUnit();
}

auto CompilationUnit::macro_definitions(llvm::StringRef name)
    -> llvm::SmallVector<const clang::MacroInfo*> {
    auto& pp = instance->getPreprocessor();
    llvm::SmallVector<const clang::MacroInfo*> definitions;
    for(const auto* directive = pp.getLocalMacroDirectiveHistory(pp.getIdentifierInfo(name));
        directive;
        directive = directive->getPrevious()) {
        if(const auto* definition = llvm::dyn_cast<clang::DefMacroDirective>(directive)) {
            definitions.push_back(definition->getInfo());
        }
    }
    ranges::reverse(definitions);
    return definitions;
}

auto CompilationUnit::diagnostics() -> llvm::ArrayRef<Diagnostic> {
    return collected_diagnostics;
}

auto CompilationUnit::top_level_decls() -> llvm::ArrayRef<clang::Decl*> {
    return collected_decls;
}

auto CompilationUnit::instantiations() -> llvm::ArrayRef<const clang::Decl*> {
    return collected_instantiations;
}

chrono::milliseconds CompilationUnit::started_at() {
    return build_time;
}

clang::LangOptions& CompilationUnit::lang_options() {
    return instance->getLangOpts();
}

auto CompilationUnit::keywords() -> const clang::IdentifierTable& {
    return instance->getPreprocessor().getIdentifierTable();
}

std::vector<ReportedInput> CompilationUnit::deps() {
    if(!completed()) {
        return {};
    }
    llvm::StringMap<std::uint64_t> deps;
    // The focus file may be remapped (an open buffer, a preamble truncated to
    // its bound, or a header context's suffix appended), so a cyclic include
    // or __has_include reaching it must never record those bytes as a disk
    // dependency.
    auto focus = file_path(focus_file().file());

    // Hash the buffer the compiler read for this fid — the consumed bytes.
    // The same path can appear under several fids (repeated includes); any
    // of their buffers holds the same content, so the first one wins.
    // LIMITATION: clang gives the hardlinked spellings of one file one
    // FileEntry, so a unit reading two (Boost's `b2 headers`, a Nix store
    // after optimise) reports the first alone: a save replacing the other
    // leaves the unit current, and the index files the other's entries
    // under the first. Naming the inputs from the directives' spellings
    // would keep both.
    auto add_fid = [&](clang::FileID fid) {
        if(synthesized(fid)) {
            return;
        }
        auto path = file_path(fid);
        if(path.empty() || path == focus) {
            return;
        }
        auto it = deps.try_emplace(path, 0).first;
        if(it->second == 0) {
            if(auto buffer = SM().getBufferDataOrNone(fid)) {
                it->second = vfs::content_hash(*buffer);
            }
        }
    };

    /// Embedded files have no FileID (clang delivers their contents as a
    /// single annotation token). Processing the directive loaded the file
    /// into the SourceManager's content cache, so this looks up the very
    /// buffer the build consumed; only an existence-only check whose
    /// content was never read loads it here instead. An unreadable file
    /// hashes as 0 and the snapshot capture falls back to
    /// a started_at-guarded disk hash.
    auto add_file = [&](clang::OptionalFileEntryRef file) {
        if(!file || origin(*file)) {
            return;
        }
        auto path = file_path(*file);
        if(path.empty() || path == focus) {
            return;
        }
        auto it = deps.try_emplace(path, 0).first;
        if(it->second == 0) {
            if(auto buffer = SM().getMemoryBufferForFileOrNone(*file)) {
                it->second = vfs::content_hash(buffer->getBuffer());
            }
        }
    };

    for(auto& [fid, directive]: directives()) {
        for(auto& include: directive.includes) {
            if(!include.skipped && include.fid.isValid()) {
                add_fid(include.fid);
            }
        }

        for(auto& has_include: directive.has_includes) {
            add_file(has_include.file);
        }

        /// FIXME: A not-found `#embed` or `__has_embed` leaves no trace, so
        /// creating the file later cannot invalidate products built while it
        /// was missing (failed includes and `__has_include` are recorded, see
        /// absent()).
        for(auto& embed: directive.embeds) {
            add_file(embed.file);
        }

        for(auto& has_embed: directive.has_embeds) {
            add_file(has_embed.file);
        }
    }

    std::vector<ReportedInput> result;
    for(auto& overlay: vfs_overlays()) {
        if(overlay.absent) {
            result.push_back(std::move(overlay));
        } else {
            auto it = deps.try_emplace(overlay.path, overlay.hash).first;
            if(it->second == 0) {
                it->second = overlay.hash;
            }
        }
    }

    llvm::StringSet<> emitted_canonical;
    auto aliases = physical_aliases();
    result.reserve(result.size() + deps.size() + aliases.size());
    for(auto& [accessed, canonical]: aliases) {
        auto it = deps.find(canonical);
        std::uint64_t hash = it != deps.end() ? it->second : 0;
        result.push_back({.path = canonical, .hash = hash, .accessed = accessed});
        emitted_canonical.insert(canonical);
    }
    for(auto& dep: deps) {
        if(!emitted_canonical.contains(dep.getKey())) {
            result.push_back({.path = dep.getKey().str(), .hash = dep.getValue()});
        }
    }
    for(auto& path: absent()) {
        result.push_back({.path = std::move(path), .absent = true});
    }

    return result;
}

std::vector<std::string> CompilationUnit::absent() {
    return absent_places(absent_paths);
}

clang::TranslationUnitDecl* CompilationUnit::tu() {
    return instance->getASTContext().getTranslationUnitDecl();
}

llvm::DenseMap<clang::FileID, Directive>& CompilationUnit::directives() {
    return collected_directives;
}

clang::ASTContext& CompilationUnit::context() {
    return instance->getASTContext();
}

clang::Sema& CompilationUnit::sema() {
    return instance->getSema();
}

}  // namespace clice
