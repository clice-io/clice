module clice;

import :compile.compilation;
import :compile.include_cleaner;
import :vfs.path;

namespace clice {

namespace {

// PragmaIncludes keeps its maps private and has no public deserialization
// API; explicit instantiations grant access to those six fields so clice can
// reconstruct PragmaIncludes across worker processes without patching LLVM.

template <auto Member>
struct PublicAccess {
    friend llvm::DenseMap<llvm::sys::fs::UniqueID, llvm::StringRef>&
        pi_public(clang::include_cleaner::PragmaIncludes& pi) {
        return pi.*Member;
    }
};

template <auto Member>
struct ExportByAccess {
    friend llvm::DenseMap<llvm::sys::fs::UniqueID, llvm::SmallVector<llvm::StringRef>>&
        pi_export_by(clang::include_cleaner::PragmaIncludes& pi) {
        return pi.*Member;
    }
};

template <auto Member>
struct StdExportByAccess {
    friend llvm::DenseMap<clang::tooling::stdlib::Header, llvm::SmallVector<llvm::StringRef>>&
        pi_std_export_by(clang::include_cleaner::PragmaIncludes& pi) {
        return pi.*Member;
    }
};

template <auto Member>
struct NonSelfContainedAccess {
    friend llvm::DenseSet<llvm::sys::fs::UniqueID>&
        pi_non_self_contained(clang::include_cleaner::PragmaIncludes& pi) {
        return pi.*Member;
    }
};

template <auto Member>
struct ShouldKeepAccess {
    friend llvm::DenseSet<llvm::sys::fs::UniqueID>&
        pi_should_keep(clang::include_cleaner::PragmaIncludes& pi) {
        return pi.*Member;
    }
};

template <auto Member>
struct ArenaAccess {
    friend std::vector<std::shared_ptr<const llvm::BumpPtrAllocator>>&
        pi_arena(clang::include_cleaner::PragmaIncludes& pi) {
        return pi.*Member;
    }
};

template struct PublicAccess<&clang::include_cleaner::PragmaIncludes::IWYUPublic>;
template struct ExportByAccess<&clang::include_cleaner::PragmaIncludes::IWYUExportBy>;
template struct StdExportByAccess<&clang::include_cleaner::PragmaIncludes::StdIWYUExportBy>;
template struct NonSelfContainedAccess<
    &clang::include_cleaner::PragmaIncludes::NonSelfContainedFiles>;
template struct ShouldKeepAccess<&clang::include_cleaner::PragmaIncludes::ShouldKeep>;
template struct ArenaAccess<&clang::include_cleaner::PragmaIncludes::Arena>;

llvm::DenseMap<llvm::sys::fs::UniqueID, llvm::StringRef>&
    pi_public(clang::include_cleaner::PragmaIncludes& pi);
llvm::DenseMap<llvm::sys::fs::UniqueID, llvm::SmallVector<llvm::StringRef>>&
    pi_export_by(clang::include_cleaner::PragmaIncludes& pi);
llvm::DenseMap<clang::tooling::stdlib::Header, llvm::SmallVector<llvm::StringRef>>&
    pi_std_export_by(clang::include_cleaner::PragmaIncludes& pi);
llvm::DenseSet<llvm::sys::fs::UniqueID>&
    pi_non_self_contained(clang::include_cleaner::PragmaIncludes& pi);
llvm::DenseSet<llvm::sys::fs::UniqueID>& pi_should_keep(clang::include_cleaner::PragmaIncludes& pi);
std::vector<std::shared_ptr<const llvm::BumpPtrAllocator>>&
    pi_arena(clang::include_cleaner::PragmaIncludes& pi);

void sort_unique(auto& vec) {
    ranges::sort(vec);
    vec.erase(ranges::unique(vec).begin(), vec.end());
}

}  // namespace

void inject_pragmas(clang::include_cleaner::PragmaIncludes& out,
                    const RecordedPragmas& pragmas,
                    clang::FileManager& fm,
                    clang::tooling::stdlib::Lang lang) {
    if(pragmas.empty()) {
        return;
    }

    auto arena = std::make_shared<llvm::BumpPtrAllocator>();
    llvm::StringSaver saver(*arena);

    auto resolve_uid = [&](llvm::StringRef path) -> std::optional<llvm::sys::fs::UniqueID> {
        if(auto file = fm.getOptionalFileRef(path)) {
            return file->getUniqueID();
        }
        return std::nullopt;
    };

    auto& pub_map = pi_public(out);
    for(const auto& [path, spelling]: pragmas.iwyu_public) {
        if(auto uid = resolve_uid(path)) {
            pub_map.insert({*uid, spelling.empty() ? llvm::StringRef() : saver.save(spelling)});
        }
    }

    auto& export_map = pi_export_by(out);
    for(const auto& [path, exporters]: pragmas.iwyu_export_by) {
        if(auto uid = resolve_uid(path)) {
            auto& dst = export_map[*uid];
            for(const auto& exporter: exporters) {
                dst.push_back(saver.save(exporter));
            }
            sort_unique(dst);
        }
    }

    auto& std_export_map = pi_std_export_by(out);
    for(const auto& [std_name, exporters]: pragmas.std_iwyu_export_by) {
        if(auto header = clang::tooling::stdlib::Header::named(std_name, lang)) {
            auto& dst = std_export_map[*header];
            for(const auto& exporter: exporters) {
                dst.push_back(saver.save(exporter));
            }
            sort_unique(dst);
        }
    }

    auto& non_sc = pi_non_self_contained(out);
    for(const auto& path: pragmas.non_self_contained) {
        if(auto uid = resolve_uid(path)) {
            non_sc.insert(*uid);
        }
    }

    auto& keep = pi_should_keep(out);
    for(const auto& path: pragmas.should_keep) {
        if(auto uid = resolve_uid(path)) {
            keep.insert(*uid);
        }
    }

    pi_arena(out).push_back(std::move(arena));
}

void mark_keep(clang::include_cleaner::PragmaIncludes& out, llvm::sys::fs::UniqueID id) {
    pi_should_keep(out).insert(id);
}

class IncludeCleanerRecorder {
public:
    IncludeCleanerRecorder(CompilationUnit& unit,
                           clang::Preprocessor& pp,
                           bool record_focus_file,
                           bool live_macros,
                           std::uint32_t initial_keep_blocks,
                           std::uint32_t initial_export_blocks) :
        unit(unit), pp(pp), sm(pp.getSourceManager()), header_info(pp.getHeaderSearchInfo()),
        lang(pp.getLangOpts().CPlusPlus ? clang::tooling::stdlib::Lang::CXX
                                        : clang::tooling::stdlib::Lang::C),
        record_focus_file(record_focus_file), live_macros(live_macros) {
        if(record_focus_file) {
            for(std::uint32_t i = 0; i < initial_keep_blocks; i += 1) {
                keep_stack.push_back({.seen_at_line = 0, .block = true});
            }
            for(std::uint32_t i = 0; i < initial_export_blocks; i += 1) {
                export_stack.push_back(
                    {.seen_at_line = 0, .seen_at_file = sm.getMainFileID(), .block = true});
            }
        }
    }

    ~IncludeCleanerRecorder() {
        detach();
    }

    void attach() {
        auto proxy = std::make_unique<Callbacks>(this);
        callbacks = proxy.get();
        pp.addCommentHandler(callbacks);
        pp.addPPCallbacks(std::move(proxy));
    }

    void detach() {
        if(callbacks) {
            pp.removeCommentHandler(callbacks);
            callbacks->detach();
            callbacks = nullptr;
        }
    }

    void finish(PreambleIncludeData& preamble_out, BodyIncludeData& body_out) {
        detach();

        RecordedPragmas pragmas;
        pragmas.iwyu_public.reserve(iwyu_public.size());
        for(const auto& entry: iwyu_public) {
            pragmas.iwyu_public.emplace_back(entry.getKey().str(), entry.getValue());
        }
        ranges::sort(pragmas.iwyu_public);

        pragmas.iwyu_export_by.reserve(iwyu_export_by.size());
        for(auto& entry: iwyu_export_by) {
            sort_unique(entry.getValue());
            pragmas.iwyu_export_by.emplace_back(entry.getKey().str(), std::move(entry.getValue()));
        }
        ranges::sort(pragmas.iwyu_export_by, {}, [](const auto& item) { return item.first; });

        pragmas.std_iwyu_export_by.reserve(std_iwyu_export_by.size());
        for(auto& entry: std_iwyu_export_by) {
            sort_unique(entry.getValue());
            pragmas.std_iwyu_export_by.emplace_back(entry.getKey().str(),
                                                    std::move(entry.getValue()));
        }
        ranges::sort(pragmas.std_iwyu_export_by, {}, [](const auto& item) { return item.first; });

        pragmas.non_self_contained.reserve(non_self_contained.size());
        for(const auto& entry: non_self_contained) {
            pragmas.non_self_contained.push_back(entry.getKey().str());
        }
        ranges::sort(pragmas.non_self_contained);

        pragmas.should_keep.reserve(should_keep.size());
        for(const auto& entry: should_keep) {
            pragmas.should_keep.push_back(entry.getKey().str());
        }
        ranges::sort(pragmas.should_keep);

        if(live_macros) {
            sort_unique(focus_keep_lines);
            body_out.includes = std::move(includes);
            body_out.macro_refs = std::move(live_macro_refs);
            body_out.pragmas = std::move(pragmas);
            body_out.keep_lines = std::move(focus_keep_lines);
        } else {
            std::uint32_t open_keep = 0;
            std::uint32_t open_export = 0;
            if(record_focus_file) {
                for(const auto& entry: keep_stack) {
                    if(entry.block) {
                        open_keep += 1;
                    }
                }
                for(const auto& entry: export_stack) {
                    if(entry.block && entry.seen_at_file == sm.getMainFileID()) {
                        open_export += 1;
                    }
                }
            }
            preamble_out.includes = std::move(includes);
            preamble_out.macro_refs = std::move(recorded_macro_refs);
            preamble_out.pragmas = std::move(pragmas);
            preamble_out.open_keep_blocks = open_keep;
            preamble_out.open_export_blocks = open_export;
        }
    }

private:
    class Callbacks final : public clang::PPCallbacks, public clang::CommentHandler {
    public:
        explicit Callbacks(IncludeCleanerRecorder* owner) : owner(owner) {}

        ~Callbacks() override {
            if(owner) {
                owner->callbacks = nullptr;
            }
        }

        void detach() {
            owner = nullptr;
        }

        void FileChanged(clang::SourceLocation loc,
                         FileChangeReason reason,
                         clang::SrcMgr::CharacteristicKind,
                         clang::FileID prev_fid) override {
            if(owner) {
                owner->on_file_changed(loc, reason, prev_fid);
            }
        }

        void InclusionDirective(clang::SourceLocation hash_loc,
                                const clang::Token&,
                                llvm::StringRef file_name,
                                bool is_angled,
                                clang::CharSourceRange,
                                clang::OptionalFileEntryRef file,
                                llvm::StringRef,
                                llvm::StringRef,
                                const clang::Module*,
                                bool,
                                clang::SrcMgr::CharacteristicKind) override {
            if(owner) {
                owner->on_inclusion_directive(hash_loc, file_name, is_angled, file);
            }
        }

        void MacroExpands(const clang::Token& macro_name,
                          const clang::MacroDefinition& md,
                          clang::SourceRange,
                          const clang::MacroArgs*) override {
            if(owner) {
                if(const auto* mi = md.getMacroInfo()) {
                    owner->record_macro_ref(macro_name, *mi, true);
                }
            }
        }

        void MacroDefined(const clang::Token&, const clang::MacroDirective* md) override {
            if(owner) {
                owner->on_macro_defined(md);
            }
        }

        void MacroUndefined(const clang::Token& macro_name,
                            const clang::MacroDefinition& md,
                            const clang::MacroDirective*) override {
            if(owner) {
                if(const auto* mi = md.getMacroInfo()) {
                    owner->record_macro_ref(macro_name, *mi, true);
                }
            }
        }

        void Ifdef(clang::SourceLocation,
                   const clang::Token& tok,
                   const clang::MacroDefinition& md) override {
            if(owner) {
                if(const auto* mi = md.getMacroInfo()) {
                    owner->record_macro_ref(tok, *mi, false);
                }
            }
        }

        void Ifndef(clang::SourceLocation,
                    const clang::Token& tok,
                    const clang::MacroDefinition& md) override {
            if(owner) {
                if(const auto* mi = md.getMacroInfo()) {
                    owner->record_macro_ref(tok, *mi, false);
                }
            }
        }

        using clang::PPCallbacks::Elifdef;
        using clang::PPCallbacks::Elifndef;

        void Elifdef(clang::SourceLocation,
                     const clang::Token& tok,
                     const clang::MacroDefinition& md) override {
            if(owner) {
                if(const auto* mi = md.getMacroInfo()) {
                    owner->record_macro_ref(tok, *mi, false);
                }
            }
        }

        void Elifndef(clang::SourceLocation,
                      const clang::Token& tok,
                      const clang::MacroDefinition& md) override {
            if(owner) {
                if(const auto* mi = md.getMacroInfo()) {
                    owner->record_macro_ref(tok, *mi, false);
                }
            }
        }

        void Defined(const clang::Token& tok,
                     const clang::MacroDefinition& md,
                     clang::SourceRange) override {
            if(owner) {
                if(const auto* mi = md.getMacroInfo()) {
                    owner->record_macro_ref(tok, *mi, false);
                }
            }
        }

        bool HandleComment(clang::Preprocessor&, clang::SourceRange range) override {
            if(owner) {
                owner->on_comment(range);
            }
            return false;
        }

    private:
        IncludeCleanerRecorder* owner = nullptr;
    };

    void on_file_changed(clang::SourceLocation,
                         clang::PPCallbacks::FileChangeReason reason,
                         clang::FileID prev_fid) {
        if(reason == clang::PPCallbacks::ExitFile) {
            while(!export_stack.empty() && export_stack.back().seen_at_file == prev_fid) {
                export_stack.pop_back();
            }
            if(auto fe = sm.getFileEntryRefForID(prev_fid)) {
                auto key = unit.file_path(*fe);
                if(clang::tooling::isSelfContainedHeader(*fe, sm, header_info)) {
                    non_self_contained.erase(key);
                } else {
                    non_self_contained.insert(key);
                }
            }
        }
    }

    void on_inclusion_directive(clang::SourceLocation hash_loc,
                                llvm::StringRef file_name,
                                bool is_angled,
                                clang::OptionalFileEntryRef file) {
        auto hash_fid = unit.file_id(hash_loc);
        bool in_focus = record_focus_file && hash_fid == sm.getMainFileID();
        auto hash_line = unit.presumed_location(hash_loc).getLine();

        std::optional<std::string> std_header_name;
        if(is_angled) {
            auto bracketed = std::format("<{}>", file_name);
            if(auto std_header = clang::tooling::stdlib::Header::named(bracketed, lang)) {
                std_header_name = std_header->name().str();
            }
        }
        check_for_export(hash_fid, hash_line, std_header_name, file);
        if(in_focus) {
            check_for_keep(hash_line, file);
        }

        if(!in_focus) {
            return;
        }
        auto [written_fid, hash_offset] = unit.written_at(hash_loc);
        // Synthesized header contexts append `#include "<suffix>"` past the
        // focus file's text; ignore anything outside the focus file itself.
        if(!unit.focus_file().contains(written_fid) ||
           hash_offset >= unit.focus_file().content().size()) {
            return;
        }
        includes.push_back({
            .spelled = file_name.str(),
            .resolved = file ? unit.file_path(*file).str() : std::string(),
            .hash_offset = hash_offset,
            .line = hash_line,
            .angled = is_angled,
        });
    }

    void check_for_export(clang::FileID including_file,
                          std::uint32_t hash_line,
                          const std::optional<std::string>& std_header_name,
                          clang::OptionalFileEntryRef included_file) {
        while(!export_stack.empty() && export_stack.back().seen_at_file == including_file &&
              !export_stack.back().block && export_stack.back().seen_at_line < hash_line) {
            export_stack.pop_back();
        }
        if(export_stack.empty()) {
            return;
        }
        auto& top = export_stack.back();
        if(top.seen_at_file != including_file) {
            return;
        }
        if((top.block && hash_line > top.seen_at_line) || top.seen_at_line == hash_line) {
            if(record_focus_file && top.seen_at_file == sm.getMainFileID()) {
                // Focus-file export marks the header kept without recording
                // the builder's filename into `iwyu_export_by`, preserving
                // shared preamble PCHs.
                if(included_file) {
                    should_keep.insert(unit.file_path(*included_file));
                }
            } else {
                if(included_file) {
                    iwyu_export_by[unit.file_path(*included_file)].push_back(top.path);
                }
                if(std_header_name) {
                    std_iwyu_export_by[*std_header_name].push_back(top.path);
                }
            }
        }
        if(!top.block) {
            export_stack.pop_back();
        }
    }

    void check_for_keep(std::uint32_t hash_line, clang::OptionalFileEntryRef included_file) {
        while(!keep_stack.empty() && !keep_stack.back().block &&
              keep_stack.back().seen_at_line < hash_line) {
            keep_stack.pop_back();
        }
        if(keep_stack.empty()) {
            return;
        }
        auto& top = keep_stack.back();
        if(included_file &&
           ((top.block && hash_line > top.seen_at_line) || top.seen_at_line == hash_line)) {
            should_keep.insert(unit.file_path(*included_file));
        }
        if(!top.block) {
            keep_stack.pop_back();
        }
    }

    void on_comment(clang::SourceRange range) {
        auto pragma = clang::tooling::parseIWYUPragma(sm.getCharacterData(range.getBegin()));
        if(!pragma) {
            return;
        }
        auto comment_fid = unit.file_id(range.getBegin());
        auto comment_line = unit.presumed_location(range.getBegin()).getLine();
        bool in_focus = record_focus_file && comment_fid == sm.getMainFileID();

        if(in_focus) {
            if(pragma->starts_with("keep") || pragma->starts_with("associated")) {
                keep_stack.push_back({.seen_at_line = comment_line, .block = false});
                if(live_macros) {
                    focus_keep_lines.push_back(comment_line);
                }
            } else if(pragma->starts_with("begin_keep")) {
                keep_stack.push_back({.seen_at_line = comment_line, .block = true});
            } else if(pragma->starts_with("end_keep")) {
                while(!keep_stack.empty() && !keep_stack.back().block) {
                    keep_stack.pop_back();
                }
                if(!keep_stack.empty() && keep_stack.back().block) {
                    keep_stack.pop_back();
                }
            }
        }

        auto fe = sm.getFileEntryRefForID(comment_fid);
        if(!fe) {
            return;
        }
        auto key = unit.file_path(*fe);
        if(pragma->consume_front("private")) {
            std::string public_header;
            if(pragma->consume_front(", include ")) {
                if(pragma->starts_with("<") || pragma->starts_with("\"")) {
                    public_header = pragma->str();
                } else {
                    public_header = std::format("\"{}\"", *pragma);
                }
            }
            iwyu_public.try_emplace(key, std::move(public_header));
            return;
        }
        if(pragma->consume_front("always_keep")) {
            should_keep.insert(key);
            return;
        }
        if(pragma->starts_with("export")) {
            export_stack.push_back({.seen_at_line = comment_line,
                                    .seen_at_file = comment_fid,
                                    .path = fe->getName().str(),
                                    .block = false});
            if(in_focus && live_macros) {
                focus_keep_lines.push_back(comment_line);
            }
        } else if(pragma->starts_with("begin_exports")) {
            export_stack.push_back({.seen_at_line = comment_line,
                                    .seen_at_file = comment_fid,
                                    .path = fe->getName().str(),
                                    .block = true});
        } else if(pragma->starts_with("end_exports")) {
            while(!export_stack.empty() && export_stack.back().seen_at_file == comment_fid &&
                  !export_stack.back().block) {
                export_stack.pop_back();
            }
            if(!export_stack.empty() && export_stack.back().block &&
               export_stack.back().seen_at_file == comment_fid) {
                export_stack.pop_back();
            }
        }
    }

    void on_macro_defined(const clang::MacroDirective* md) {
        if(!record_focus_file || !md || unit.file_id(md->getLocation()) != sm.getMainFileID()) {
            return;
        }
        const auto* mi = md->getMacroInfo();
        if(!mi) {
            return;
        }
        for(const auto& tok: mi->tokens()) {
            auto* ii = tok.getIdentifierInfo();
            if(!ii || !ii->hadMacroDefinition() || ranges::contains(mi->params(), ii)) {
                continue;
            }
            if(const auto* target = pp.getMacroInfo(ii)) {
                record_macro_ref(tok, *target, true);
            }
        }
    }

    void record_macro_ref(const clang::Token& tok, const clang::MacroInfo& mi, bool explicit_ref) {
        if(!record_focus_file || mi.isBuiltinMacro()) {
            return;
        }
        auto ref_loc = tok.getLocation();
        auto [ref_fid, ref_offset] = unit.written_at(ref_loc);
        if(ref_fid != sm.getMainFileID() || ref_offset >= unit.focus_file().content().size()) {
            return;
        }
        if(live_macros) {
            live_macro_refs.push_back({
                clang::include_cleaner::Macro{tok.getIdentifierInfo(), mi.getDefinitionLoc()},
                ref_loc,
                explicit_ref ? clang::include_cleaner::RefType::Explicit
                             : clang::include_cleaner::RefType::Ambiguous,
            });
            return;
        }
        auto def_loc = mi.getDefinitionLoc();
        if(def_loc.isInvalid()) {
            return;
        }
        auto [def_fid, def_offset] = unit.written_at(def_loc);
        std::string def_file;
        if(def_fid.isValid() && !unit.is_builtin_file(def_fid)) {
            if(auto fe = sm.getFileEntryRefForID(def_fid)) {
                def_file = unit.file_path(*fe).str();
            }
        }
        recorded_macro_refs.push_back({
            .name = tok.getIdentifierInfo()->getName().str(),
            .def_file = std::move(def_file),
            .def_offset = def_offset,
            .ref_offset = ref_offset,
            .explicit_ref = explicit_ref,
        });
    }

private:
    struct ExportPragma {
        std::uint32_t seen_at_line = 0;
        clang::FileID seen_at_file;
        /// Preserved as `FileEntry::getName()` so `PragmaIncludes::getExporters`
        /// opens the header under the name Clang found it by.
        std::string path;
        bool block = false;
    };

    struct KeepPragma {
        std::uint32_t seen_at_line = 0;
        bool block = false;
    };

    CompilationUnit& unit;

    clang::Preprocessor& pp;

    const clang::SourceManager& sm;

    const clang::HeaderSearch& header_info;

    clang::tooling::stdlib::Lang lang;

    bool record_focus_file = false;

    bool live_macros = false;

    Callbacks* callbacks = nullptr;

    std::vector<ExportPragma> export_stack;

    std::vector<KeepPragma> keep_stack;

    std::vector<std::uint32_t> focus_keep_lines;

    llvm::StringMap<std::string> iwyu_public;

    llvm::StringMap<std::vector<std::string>> iwyu_export_by;

    llvm::StringMap<std::vector<std::string>> std_iwyu_export_by;

    llvm::StringSet<> non_self_contained;

    llvm::StringSet<> should_keep;

    std::vector<RecordedInclude> includes;

    std::vector<RecordedMacroRef> recorded_macro_refs;

    std::vector<clang::include_cleaner::SymbolReference> live_macro_refs;
};

void IncludeCleanerRecorderDeleter::operator()(IncludeCleanerRecorder* recorder) const {
    delete recorder;
}

IncludeCleanerRecorderPtr attach_include_recorder(CompilationUnit& unit,
                                                  clang::Preprocessor& pp,
                                                  bool record_focus_file,
                                                  bool live_macros,
                                                  std::uint32_t initial_keep_blocks,
                                                  std::uint32_t initial_export_blocks) {
    IncludeCleanerRecorderPtr recorder(new IncludeCleanerRecorder(unit,
                                                                  pp,
                                                                  record_focus_file,
                                                                  live_macros,
                                                                  initial_keep_blocks,
                                                                  initial_export_blocks));
    recorder->attach();
    return recorder;
}

void finish_include_recorder(IncludeCleanerRecorder& recorder,
                             PreambleIncludeData& preamble_out,
                             BodyIncludeData& body_out) {
    recorder.finish(preamble_out, body_out);
}

}  // namespace clice
