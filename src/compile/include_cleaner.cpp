module clice;

import :compile.compilation;
import :compile.include_cleaner;
import :vfs.path;

namespace clice::include_cleaner {

namespace {

void sort_unique(auto& vec) {
    ranges::sort(vec);
    vec.erase(ranges::unique(vec).begin(), vec.end());
}

}  // namespace

class Recorder {
public:
    Recorder(CompilationUnit& unit,
             clang::Preprocessor& pp,
             RecordMode mode,
             OpenBlocks open_blocks) :
        unit(unit), pp(pp), sm(pp.getSourceManager()), header_info(pp.getHeaderSearchInfo()),
        lang(pp.getLangOpts().CPlusPlus ? clang::tooling::stdlib::Lang::CXX
                                        : clang::tooling::stdlib::Lang::C),
        mode(mode) {
        if(record_focus_file()) {
            for(std::uint32_t i = 0; i < open_blocks.keep; i += 1) {
                keep_stack.push_back({.seen_at_line = 0, .block = true});
            }
            for(std::uint32_t i = 0; i < open_blocks.exports; i += 1) {
                export_stack.push_back(
                    {.seen_at_line = 0, .seen_at_file = sm.getMainFileID(), .block = true});
            }
        }
    }

    ~Recorder() {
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

    PreambleRecord finish_preamble() {
        assert(!live_macros() && "preamble finish on body recorder");
        detach();
        OpenBlocks open;
        if(record_focus_file()) {
            for(const auto& entry: keep_stack) {
                if(entry.block) {
                    open.keep += 1;
                }
            }
            for(const auto& entry: export_stack) {
                if(entry.block && entry.seen_at_file == sm.getMainFileID()) {
                    open.exports += 1;
                }
            }
        }
        return {
            .includes = std::move(includes),
            .macro_refs = std::move(recorded_macro_refs),
            .pragmas = finish_pragmas(),
            .open_blocks = open,
        };
    }

    BodyRecord finish_body() {
        assert(live_macros() && "body finish on preamble recorder");
        detach();
        sort_unique(focus_keep_lines);
        return {
            .includes = std::move(includes),
            .macro_refs = std::move(live_macro_refs),
            .pragmas = finish_pragmas(),
            .keep_lines = std::move(focus_keep_lines),
        };
    }

private:
    bool record_focus_file() const {
        return mode != RecordMode::HeaderPragmas;
    }

    bool live_macros() const {
        return mode == RecordMode::Body;
    }

    Pragmas finish_pragmas() {
        Pragmas pragmas;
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
        return pragmas;
    }
    class Callbacks final : public clang::PPCallbacks, public clang::CommentHandler {
    public:
        explicit Callbacks(Recorder* owner) : owner(owner) {}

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
        Recorder* owner = nullptr;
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
        bool in_focus = record_focus_file() && unit.focus_file().contains(hash_fid);
        if(!in_focus && export_stack.empty()) {
            return;
        }
        auto hash_ploc = unit.presumed_location(hash_loc);
        if(hash_ploc.isInvalid()) {
            return;
        }
        auto hash_line = hash_ploc.getLine();
        if(!export_stack.empty()) {
            check_for_export(hash_fid, hash_line, file_name, is_angled, file);
        }
        if(!in_focus) {
            return;
        }
        if(!keep_stack.empty()) {
            check_for_keep(hash_line, file);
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
                          llvm::StringRef file_name,
                          bool is_angled,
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
            if(record_focus_file() && top.seen_at_file == sm.getMainFileID()) {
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
                if(is_angled) {
                    auto bracketed = std::format("<{}>", file_name);
                    if(auto std_header = clang::tooling::stdlib::Header::named(bracketed, lang)) {
                        std_iwyu_export_by[std_header->name()].push_back(top.path);
                    }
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
        if(range.getBegin().isInvalid()) {
            return;
        }
        auto pragma = clang::tooling::parseIWYUPragma(sm.getCharacterData(range.getBegin()));
        if(!pragma) {
            return;
        }
        auto comment_ploc = unit.presumed_location(range.getBegin());
        if(comment_ploc.isInvalid()) {
            return;
        }
        auto comment_fid = unit.file_id(range.getBegin());
        auto comment_line = comment_ploc.getLine();
        bool in_focus = record_focus_file() && comment_fid == sm.getMainFileID();

        if(in_focus) {
            if(pragma->starts_with("keep") || pragma->starts_with("associated")) {
                keep_stack.push_back({.seen_at_line = comment_line, .block = false});
                if(live_macros()) {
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
            if(in_focus && live_macros()) {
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
        if(!record_focus_file() || !md ||
           !unit.focus_file().contains(unit.file_id(md->getLocation()))) {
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
        if(!record_focus_file() || mi.isBuiltinMacro() || !tok.getIdentifierInfo()) {
            return;
        }
        auto ref_loc = tok.getLocation();
        if(!unit.focus_file().contains(unit.file_id(sm.getSpellingLoc(ref_loc)))) {
            return;
        }
        auto [ref_fid, ref_offset] = unit.written_at(ref_loc);
        if(ref_fid != sm.getMainFileID() || ref_offset >= unit.focus_file().content().size()) {
            return;
        }
        if(live_macros()) {
            // Re-anchor in MainFileID so upstream `walkUsed`'s
            // `isWrittenInMainFile` check keeps macros spelled in `PreambleFileID`.
            live_macro_refs.push_back({
                clang::include_cleaner::Macro{tok.getIdentifierInfo(), mi.getDefinitionLoc()},
                unit.focus_file().location(ref_offset),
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

    RecordMode mode;

    Callbacks* callbacks = nullptr;

    std::vector<ExportPragma> export_stack;

    std::vector<KeepPragma> keep_stack;

    std::vector<std::uint32_t> focus_keep_lines;

    llvm::StringMap<std::string> iwyu_public;

    llvm::StringMap<std::vector<std::string>> iwyu_export_by;

    llvm::StringMap<std::vector<std::string>> std_iwyu_export_by;

    llvm::StringSet<> non_self_contained;

    llvm::StringSet<> should_keep;

    std::vector<Include> includes;

    std::vector<MacroRef> recorded_macro_refs;

    std::vector<clang::include_cleaner::SymbolReference> live_macro_refs;
};

void RecorderDeleter::operator()(Recorder* recorder) const {
    delete recorder;
}

RecorderPtr attach_recorder(CompilationUnit& unit,
                            clang::Preprocessor& pp,
                            RecordMode mode,
                            OpenBlocks open_blocks) {
    RecorderPtr recorder(new Recorder(unit, pp, mode, open_blocks));
    recorder->attach();
    return recorder;
}

PreambleRecord finish_preamble(Recorder& recorder) {
    return recorder.finish_preamble();
}

BodyRecord finish_body(Recorder& recorder) {
    return recorder.finish_body();
}

}  // namespace clice::include_cleaner
