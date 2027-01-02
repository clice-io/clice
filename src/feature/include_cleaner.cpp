module clice;

import :compile.compilation;
import :compile.diagnostic;
import :compile.include_cleaner;
import :feature.diagnostics;
import :feature.formatting;
import :feature.include_cleaner;
import :semantic.decls;
import :support.text;
import :syntax.lexical_scan;
import :vfs.path;

namespace clice::feature {

namespace {

namespace ic = clang::include_cleaner;
namespace stdlib = clang::tooling::stdlib;

// PragmaIncludes keeps its maps private and has no public deserialization
// API; explicit instantiations grant access to those six fields so clice can
// reconstruct PragmaIncludes across worker processes without patching LLVM.
template <typename Tag, auto Member>
struct PragmaAccess {
    friend typename Tag::Type& pi_field(Tag, ic::PragmaIncludes& pi) {
        return pi.*Member;
    }
};

struct PublicTag {
    using Type = llvm::DenseMap<llvm::sys::fs::UniqueID, llvm::StringRef>;
    friend Type& pi_field(PublicTag, ic::PragmaIncludes&);
};

struct ExportByTag {
    using Type = llvm::DenseMap<llvm::sys::fs::UniqueID, llvm::SmallVector<llvm::StringRef>>;
    friend Type& pi_field(ExportByTag, ic::PragmaIncludes&);
};

struct StdExportByTag {
    using Type = llvm::DenseMap<stdlib::Header, llvm::SmallVector<llvm::StringRef>>;
    friend Type& pi_field(StdExportByTag, ic::PragmaIncludes&);
};

struct NonSelfContainedTag {
    using Type = llvm::DenseSet<llvm::sys::fs::UniqueID>;
    friend Type& pi_field(NonSelfContainedTag, ic::PragmaIncludes&);
};

struct ShouldKeepTag {
    using Type = llvm::DenseSet<llvm::sys::fs::UniqueID>;
    friend Type& pi_field(ShouldKeepTag, ic::PragmaIncludes&);
};

struct ArenaTag {
    using Type = std::vector<std::shared_ptr<const llvm::BumpPtrAllocator>>;
    friend Type& pi_field(ArenaTag, ic::PragmaIncludes&);
};

template struct PragmaAccess<PublicTag, &ic::PragmaIncludes::IWYUPublic>;
template struct PragmaAccess<ExportByTag, &ic::PragmaIncludes::IWYUExportBy>;
template struct PragmaAccess<StdExportByTag, &ic::PragmaIncludes::StdIWYUExportBy>;
template struct PragmaAccess<NonSelfContainedTag, &ic::PragmaIncludes::NonSelfContainedFiles>;
template struct PragmaAccess<ShouldKeepTag, &ic::PragmaIncludes::ShouldKeep>;
template struct PragmaAccess<ArenaTag, &ic::PragmaIncludes::Arena>;

void sort_unique(auto& vec) {
    ranges::sort(vec);
    vec.erase(ranges::unique(vec).begin(), vec.end());
}

void inject_pragmas(ic::PragmaIncludes& out,
                    const include_cleaner::Pragmas& pragmas,
                    clang::FileManager& fm,
                    stdlib::Lang lang) {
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

    auto& pub_map = pi_field(PublicTag{}, out);
    for(const auto& [path, spelling]: pragmas.iwyu_public) {
        if(auto uid = resolve_uid(path)) {
            pub_map.insert({*uid, spelling.empty() ? llvm::StringRef() : saver.save(spelling)});
        }
    }

    auto& export_map = pi_field(ExportByTag{}, out);
    for(const auto& [path, exporters]: pragmas.iwyu_export_by) {
        if(auto uid = resolve_uid(path)) {
            auto& dst = export_map[*uid];
            for(const auto& exporter: exporters) {
                dst.push_back(saver.save(exporter));
            }
            sort_unique(dst);
        }
    }

    auto& std_export_map = pi_field(StdExportByTag{}, out);
    for(const auto& [std_name, exporters]: pragmas.std_iwyu_export_by) {
        if(auto header = stdlib::Header::named(std_name, lang)) {
            auto& dst = std_export_map[*header];
            for(const auto& exporter: exporters) {
                dst.push_back(saver.save(exporter));
            }
            sort_unique(dst);
        }
    }

    auto& non_sc = pi_field(NonSelfContainedTag{}, out);
    for(const auto& path: pragmas.non_self_contained) {
        if(auto uid = resolve_uid(path)) {
            non_sc.insert(*uid);
        }
    }

    auto& keep = pi_field(ShouldKeepTag{}, out);
    for(const auto& path: pragmas.should_keep) {
        if(auto uid = resolve_uid(path)) {
            keep.insert(*uid);
        }
    }

    pi_field(ArenaTag{}, out).push_back(std::move(arena));
}

void mark_keep(ic::PragmaIncludes& out, llvm::sys::fs::UniqueID id) {
    pi_field(ShouldKeepTag{}, out).insert(id);
}

std::vector<kotatsu::GlobPattern> compile_patterns(llvm::ArrayRef<std::string> patterns) {
    std::vector<kotatsu::GlobPattern> out;
    out.reserve(patterns.size());
    for(const auto& pattern: patterns) {
        if(auto glob = kotatsu::GlobPattern::create(pattern)) {
            out.push_back(std::move(*glob));
        }
    }
    return out;
}

bool matches_any(llvm::ArrayRef<kotatsu::GlobPattern> globs, llvm::StringRef text) {
    return ranges::any_of(globs,
                          [&](const kotatsu::GlobPattern& glob) { return glob.match(text); });
}

/// Normalize backslashes so glob patterns (always `/`-separated) match
/// header paths uniformly across platforms.
std::string slash_path(llvm::StringRef raw) {
    std::string normalized = raw.str();
    path::to_slash(normalized);
    return normalized;
}

/// Match `path` (canonical absolute path) against `globs`, both as its full
/// path and relative to `project_root` when inside it.
bool matches_file_path(llvm::ArrayRef<kotatsu::GlobPattern> globs,
                       llvm::StringRef canonical,
                       llvm::StringRef project_root) {
    if(globs.empty()) {
        return false;
    }
    if(matches_any(globs, canonical)) {
        return true;
    }
    if(!project_root.empty() && path::is_within(canonical, project_root) &&
       canonical.size() > project_root.size()) {
        auto relative = canonical.drop_front(project_root.size()).ltrim("/\\");
        if(matches_any(globs, relative)) {
            return true;
        }
    }
    return false;
}

/// Whether `header` is excluded by the configured `ignore` globs.
bool is_ignored_header(CompilationUnit& unit,
                       const ic::Header& header,
                       llvm::StringRef spelled_no_delims,
                       llvm::ArrayRef<kotatsu::GlobPattern> globs) {
    if(globs.empty()) {
        return false;
    }
    switch(header.kind()) {
        case ic::Header::Standard: return matches_any(globs, header.standard().name());
        case ic::Header::Verbatim: {
            auto verbatim = header.verbatim();
            return matches_any(globs, verbatim) || matches_any(globs, verbatim.trim("<>\""));
        }
        case ic::Header::Physical: {
            if(!spelled_no_delims.empty() && matches_any(globs, slash_path(spelled_no_delims))) {
                return true;
            }
            return matches_file_path(globs, unit.file_path(header.physical()), unit.project_root());
        }
    }
    std::unreachable();
}

/// Apply `[code_completion] quoted_includes` / `angled_includes` to a
/// spelled header, keeping standard library headers angled and preferring
/// quotes when both match.
std::string apply_delimiters(std::string spelling,
                             const ic::Header& header,
                             llvm::ArrayRef<kotatsu::GlobPattern> angled_globs,
                             llvm::ArrayRef<kotatsu::GlobPattern> quoted_globs) {
    if(header.kind() == ic::Header::Standard || spelling.size() <= 2) {
        return spelling;
    }
    bool delimited = (spelling.front() == '"' && spelling.back() == '"') ||
                     (spelling.front() == '<' && spelling.back() == '>');
    if(!delimited) {
        return spelling;
    }
    auto inner = slash_path(llvm::StringRef(spelling).drop_front().drop_back());
    if(matches_any(quoted_globs, inner)) {
        spelling.front() = '"';
        spelling.back() = '"';
    } else if(matches_any(angled_globs, inner)) {
        spelling.front() = '<';
        spelling.back() = '>';
    }
    return spelling;
}

bool is_module_exported_decl(const clang::Decl* decl) {
    if(!decl->isFromASTFile()) {
        return false;
    }
    if(decls::declares_export(decl)) {
        return true;
    }
    auto* mod = decl->getOwningModule();
    return mod && mod->isNamedModule() &&
           decl->getModuleOwnershipKind() !=
               clang::Decl::ModuleOwnershipKind::ReachableWhenImported;
}

/// Whether `symbol` is actually provided by an imported C++20 module (either
/// declared/exported by the module or re-exported via `export using`, e.g.
/// `import std;`) — never a non-exported declaration that merely happens to
/// live in an imported module's global module fragment.
bool provided_by_module(const ic::Symbol& symbol) {
    if(symbol.kind() != ic::Symbol::Declaration) {
        return false;
    }
    const clang::Decl* top = &symbol.declaration();
    while(const auto* parent = llvm::dyn_cast_or_null<clang::Decl>(top->getDeclContext())) {
        if(llvm::isa<clang::TranslationUnitDecl, clang::NamespaceDecl, clang::LinkageSpecDecl>(
               parent)) {
            break;
        }
        top = parent;
    }
    if(ranges::any_of(top->redecls(), is_module_exported_decl)) {
        return true;
    }
    const auto* named = llvm::dyn_cast<clang::NamedDecl>(top);
    if(!named || !named->getDeclName()) {
        return false;
    }
    const clang::Decl* target_canonical = top->getCanonicalDecl();
    if(const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(top)) {
        if(const auto* tmpl = record->getDescribedClassTemplate()) {
            target_canonical = tmpl->getCanonicalDecl();
        }
    } else if(const auto* fn = llvm::dyn_cast<clang::FunctionDecl>(top)) {
        if(const auto* tmpl = fn->getDescribedFunctionTemplate()) {
            target_canonical = tmpl->getCanonicalDecl();
        }
    } else if(const auto* var = llvm::dyn_cast<clang::VarDecl>(top)) {
        if(const auto* tmpl = var->getDescribedVarTemplate()) {
            target_canonical = tmpl->getCanonicalDecl();
        }
    }
    const auto* parent_dc = top->getDeclContext();
    for(const auto* dc = parent_dc ? parent_dc->getRedeclContext() : nullptr; dc;
        dc = dc->getParent() ? dc->getParent()->getRedeclContext() : nullptr) {
        for(const auto* found: dc->lookup(named->getDeclName())) {
            const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(found);
            if(shadow && is_module_exported_decl(shadow) && shadow->getTargetDecl() &&
               shadow->getTargetDecl()->getCanonicalDecl() == target_canonical) {
                return true;
            }
        }
        if(!dc->isInlineNamespace()) {
            break;
        }
    }
    return false;
}

/// Reconstruct preamble macro references into `SymbolReference`s anchored in
/// this compilation's preprocessor and focus file.
void append_preamble_macros(CompilationUnit& unit,
                            const include_cleaner::PreambleRecord& preamble,
                            std::vector<ic::SymbolReference>& out) {
    auto& pp = unit.preprocessor();
    auto focus = unit.focus_file();
    auto content_size = focus.content().size();
    for(const auto& rec: preamble.macro_refs) {
        if(rec.ref_offset >= content_size) {
            continue;
        }
        auto* ii = pp.getIdentifierInfo(rec.name);
        clang::SourceLocation def_loc;
        for(const auto* mi: views::reverse(unit.macro_definitions(rec.name))) {
            auto loc = mi->getDefinitionLoc();
            if(loc.isInvalid()) {
                continue;
            }
            auto [fid, offset] = unit.written_at(loc);
            if(rec.def_file.empty()) {
                if(!fid.isValid() || unit.is_builtin_file(fid)) {
                    def_loc = loc;
                    break;
                }
            } else if(fid.isValid() && !unit.is_builtin_file(fid) &&
                      unit.file_path(fid) == rec.def_file && offset == rec.def_offset) {
                def_loc = loc;
                break;
            }
        }
        if(def_loc.isInvalid() && !rec.def_file.empty()) {
            if(auto fid = unit.file_id(rec.def_file); fid.isValid()) {
                def_loc = unit.create_location(fid, rec.def_offset);
            }
        }
        if(def_loc.isInvalid()) {
            continue;
        }
        out.push_back({
            ic::Macro{ii, def_loc},
            focus.location(rec.ref_offset),
            rec.explicit_ref ? ic::RefType::Explicit : ic::RefType::Ambiguous,
        });
    }
}

/// Map a reference location from `walkUsed` to its spelled token span in the
/// focus file.
std::optional<LocalSourceRange> reference_range(CompilationUnit& unit, clang::SourceLocation loc) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto seen = unit.seen_at(loc);
    while(seen.file.isValid() && !focus.contains(seen.file)) {
        auto include = unit.include_location(seen.file);
        if(include.isInvalid()) {
            return std::nullopt;
        }
        seen = unit.seen_at(include);
    }
    if(!focus.contains(seen.file) || seen.offset >= content.size()) {
        return std::nullopt;
    }
    auto length = std::max<std::uint32_t>(1, unit.token_length(focus.location(seen.offset)));
    return LocalSourceRange{seen.offset,
                            std::min<std::uint32_t>(seen.offset + length, content.size())};
}

struct IncludeLineEdits {
    LocalSourceRange diag_range;
    LocalSourceRange remove_range;
    TextReplacement keep_edit;
};

/// Logical line spans and IWYU-keep edit for the `#include` starting at
/// `hash_offset`, handling backslash line continuations and trailing `//`
/// comments.
IncludeLineEdits include_line_edits(llvm::StringRef content,
                                    const LexicalInfo& lexical,
                                    std::uint32_t hash_offset) {
    auto line_start = line_begin(content, hash_offset);
    std::uint32_t logical_end = line_end(content, hash_offset);
    auto dir_it = ranges::lower_bound(lexical.directives, hash_offset, {}, [](const auto& dir) {
        return dir.range.begin;
    });
    if(dir_it != lexical.directives.end() && dir_it->range.begin == hash_offset) {
        logical_end = line_end(content, dir_it->range.end);
    }
    auto visible_end = logical_end;
    while(visible_end > hash_offset &&
          (content[visible_end - 1] == '\n' || content[visible_end - 1] == '\r')) {
        visible_end -= 1;
    }
    LocalSourceRange diag_range{hash_offset, visible_end};
    bool own_line = begins_line(content, hash_offset);
    LocalSourceRange remove_range = own_line ? LocalSourceRange{line_start, logical_end}
                                             : LocalSourceRange{hash_offset, visible_end};

    TextReplacement keep_edit;
    if(content.slice(hash_offset, visible_end).contains('\n')) {
        // Multi-line spliced `#include`: a trailing `// IWYU pragma: keep`
        // would sit on a later line than `#`, so wrap the directive in a
        // keep block.
        std::string wrapped =
            own_line ? "// IWYU pragma: begin_keep\n" : "\n// IWYU pragma: begin_keep\n";
        wrapped += content.slice(remove_range.begin, remove_range.end);
        if(!wrapped.ends_with('\n')) {
            wrapped += '\n';
        }
        wrapped += own_line ? "// IWYU pragma: end_keep\n" : "// IWYU pragma: end_keep";
        keep_edit = {remove_range, std::move(wrapped)};
    } else {
        // Insert before an existing trailing `//` comment so `parseIWYUPragma`
        // sees the pragma at the start of its own comment token.
        std::optional<std::uint32_t> line_comment_begin;
        for(const auto& comment: lexical.comments) {
            if(comment.range.begin >= visible_end) {
                break;
            }
            if(comment.kind == LexicalInfo::Comment::Kind::Line &&
               comment.range.begin >= hash_offset) {
                line_comment_begin = comment.range.begin;
                break;
            }
        }
        if(line_comment_begin) {
            keep_edit = {
                {*line_comment_begin, *line_comment_begin},
                "/* IWYU pragma: keep */ "
            };
        } else {
            keep_edit = {
                {visible_end, visible_end},
                "  // IWYU pragma: keep"
            };
        }
    }
    return {.diag_range = diag_range,
            .remove_range = remove_range,
            .keep_edit = std::move(keep_edit)};
}

/// Whether the focus file's compiler diagnostics already report an error
/// overlapping `range` (avoid piling missing-include notes onto unresolved
/// or typo-corrected error sites).
bool overlaps_error(CompilationUnit& unit, LocalSourceRange range) {
    auto focus = unit.focus_file();
    return ranges::any_of(unit.diagnostics(), [&](const Diagnostic& diag) {
        return diag.id.level >= DiagnosticLevel::Error && focus.contains(diag.fid) &&
               diag.range.valid() && diag.range.intersects(range);
    });
}

void add_includes(ic::Includes& includes,
                  FocusFile focus,
                  clang::FileManager& fm,
                  llvm::ArrayRef<include_cleaner::Include> list) {
    auto content = focus.content();
    for(const auto& rec: list) {
        if(rec.hash_offset >= content.size()) {
            continue;
        }
        ic::Include inc;
        inc.Spelled = rec.spelled;
        if(!rec.resolved.empty()) {
            inc.Resolved = fm.getOptionalFileRef(rec.resolved);
        }
        inc.HashLocation = focus.location(rec.hash_offset);
        inc.Line = rec.line;
        inc.Angled = rec.angled;
        includes.add(inc);
    }
}

}  // namespace

auto analyze_includes(CompilationUnit& unit,
                      const IncludeCleanerConfig& config,
                      const include_cleaner::PreambleRecord* preamble,
                      const include_cleaner::Pragmas* base) -> IncludeCleanerResults {
    if(!config.enabled() || unit.fatal_error() || unit.lang_options().ObjC ||
       unit.borrows_context()) {
        return {};
    }
    if(!unit.used_pch()) {
        preamble = nullptr;
        base = nullptr;
    }

    auto& pp = unit.preprocessor();
    auto& header_search = pp.getHeaderSearchInfo();
    auto& fm = pp.getFileManager();
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto focus_path = unit.file_path(focus.file());
    auto focus_entry = pp.getSourceManager().getFileEntryRefForID(focus.file());
    if(!focus_entry) {
        return {};
    }

    auto lang = unit.lang_options().CPlusPlus ? stdlib::Lang::CXX : stdlib::Lang::C;
    auto ignore_globs = compile_patterns(config.ignore);
    auto angled_globs = compile_patterns(config.angled_includes);
    auto quoted_globs = compile_patterns(config.quoted_includes);

    const auto* body = unit.include_record();

    ic::PragmaIncludes pragmas;
    if(base) {
        inject_pragmas(pragmas, *base, fm, lang);
    }
    if(preamble) {
        inject_pragmas(pragmas, preamble->pragmas, fm, lang);
    }
    if(body) {
        inject_pragmas(pragmas, body->pragmas, fm, lang);
    }

    // Build `Includes` over all focus-file `#include`s (preamble + body).
    ic::Includes includes;
    for(const auto& dir: header_search.search_dir_range()) {
        if(dir.getLookupType() == clang::DirectoryLookup::LT_NormalDir) {
            includes.addSearchDirectory(dir.getDirRef()->getName());
        }
    }

    if(preamble) {
        add_includes(includes, focus, fm, preamble->includes);
    }
    if(body) {
        add_includes(includes, focus, fm, body->includes);
    }

    // Evaluate deduced associated header (`foo.cpp` -> first `#include "foo.h"`)
    // per focus file rather than baking it into shared preamble PCHs.
    if(!includes.all().empty()) {
        const auto& first = includes.all().front();
        bool is_stdlib = first.Angled && stdlib::Header::named(first.quote(), lang).has_value();
        if(!is_stdlib && first.Resolved &&
           path::stem(unit.file_path(*first.Resolved)) == path::stem(focus_path)) {
            mark_keep(pragmas, first.Resolved->getUniqueID());
        }
    }

    // Apply trailing single-line `keep`/`associated`/`export` pragmas parsed in
    // the body onto any preamble `#include` sitting on the same line (when
    // `preamble_bound` cut right before the trailing comment).
    if(preamble && body && !body->keep_lines.empty()) {
        for(const auto& inc: includes.all()) {
            if(inc.Resolved && ranges::binary_search(body->keep_lines, inc.Line)) {
                mark_keep(pragmas, inc.Resolved->getUniqueID());
            }
        }
    }

    // Collect macro references from preamble + body.
    std::vector<ic::SymbolReference> macro_refs;
    if(preamble) {
        append_preamble_macros(unit, *preamble, macro_refs);
    }
    if(body) {
        macro_refs.append_range(body->macro_refs);
    }

    auto resource_dir = header_search.getModuleMap().getBuiltinDir();
    bool has_imported_modules =
        unit.lang_options().CPlusPlusModules && unit.context().getExternalSource() != nullptr &&
        ranges::any_of(header_search.getModuleMap().modules(), [](const auto& entry) {
            return entry.getValue() && entry.getValue()->isNamedModule();
        });
    llvm::DenseSet<const ic::Include*> used;
    llvm::DenseSet<ic::Symbol> seen_missing;
    llvm::DenseMap<ic::Header, std::string> spelling_cache;

    struct RawMissing {
        LocalSourceRange range;
        std::string symbol;
        std::string spelling;
    };
    std::vector<RawMissing> raw_missing;

    auto spell_cached = [&](const ic::Header& provider) -> const std::string& {
        auto [it, inserted] = spelling_cache.try_emplace(provider);
        if(inserted) {
            it->second = ic::spellHeader({provider, header_search, *focus_entry});
        }
        return it->second;
    };

    ic::walkUsed(
        unit.top_level_decls(),
        macro_refs,
        &pragmas,
        pp,
        [&](const ic::SymbolReference& ref, llvm::ArrayRef<ic::Header> providers) {
            bool satisfied = false;
            for(const auto& provider: providers) {
                if(provider.kind() == ic::Header::Physical &&
                   (provider.physical() == *focus_entry ||
                    provider.physical().getDir() == resource_dir)) {
                    satisfied = true;
                    continue;
                }
                for(const auto* inc: includes.match(provider)) {
                    used.insert(inc);
                    satisfied = true;
                }
            }
            if(satisfied || providers.empty() || ref.RT != ic::RefType::Explicit) {
                return;
            }
            if(has_imported_modules && provided_by_module(ref.Target)) {
                return;
            }

            // `#include_next` edge case: a spelling may still match an
            // existing include even when the physical header differs.
            const auto& raw_spelling = spell_cached(providers.front());
            if(raw_spelling.empty()) {
                return;
            }
            for(const auto* inc: includes.match(ic::Header{raw_spelling})) {
                used.insert(inc);
                satisfied = true;
            }
            if(satisfied || !config.missing || seen_missing.contains(ref.Target)) {
                return;
            }
            auto trimmed = llvm::StringRef(raw_spelling).trim("<>\"");
            if(is_ignored_header(unit, providers.front(), trimmed, ignore_globs)) {
                return;
            }
            auto range = reference_range(unit, ref.RefLocation);
            if(!range || overlaps_error(unit, *range)) {
                return;
            }
            seen_missing.insert(ref.Target);
            raw_missing.push_back({
                .range = *range,
                .symbol = ref.Target.name(),
                .spelling =
                    apply_delimiters(raw_spelling, providers.front(), angled_globs, quoted_globs),
            });
        });

    IncludeCleanerResults results;

    if(config.unused) {
        for(const auto& inc: includes.all()) {
            if(used.contains(&inc) || !inc.Resolved || inc.Resolved->getDir() == resource_dir) {
                continue;
            }
            if(pragmas.shouldKeep(*inc.Resolved)) {
                continue;
            }
            auto std_header = inc.Angled ? stdlib::Header::named(inc.quote(), lang) : std::nullopt;
            if(inc.Angled && !std_header && !config.analyze_angled) {
                continue;
            }
            // Keep private headers included by their own public facade.
            if(auto pub = pragmas.getPublic(*inc.Resolved); !pub.empty()) {
                auto suffix = slash_path(pub.trim("<>\""));
                auto normalized_focus = slash_path(focus_path);
                if(normalized_focus == suffix ||
                   (normalized_focus.size() > suffix.size() && normalized_focus.ends_with(suffix) &&
                    normalized_focus[normalized_focus.size() - suffix.size() - 1] == '/')) {
                    continue;
                }
            }
            if(std_header && matches_any(ignore_globs, std_header->name())) {
                continue;
            }
            if(is_ignored_header(unit, ic::Header{*inc.Resolved}, inc.Spelled, ignore_globs)) {
                continue;
            }
            auto hash_offset = focus.written_offset(inc.HashLocation);
            assert(hash_offset && "recorded include anchored in focus file");
            auto edits = include_line_edits(content, focus.lexical(), *hash_offset);
            results.unused.push_back({
                .range = edits.diag_range,
                .remove_range = edits.remove_range,
                .keep_edit = std::move(edits.keep_edit),
                .header = inc.quote(),
            });
        }
    }

    if(config.missing && !raw_missing.empty()) {
        ranges::stable_sort(raw_missing, {}, [](const RawMissing& item) {
            return item.range.begin;
        });

        auto style = configured_style(focus_path);
        auto include_style =
            style ? style->IncludeStyle : clang::format::getLLVMStyle().IncludeStyle;
        clang::tooling::HeaderIncludes header_includes(focus_path, content, include_style);

        for(auto& item: raw_missing) {
            llvm::StringRef ref(item.spelling);
            bool angled = ref.starts_with('<');
            auto replacement = header_includes.insert(ref.trim("<>\""),
                                                      angled,
                                                      clang::tooling::IncludeDirective::Include);
            if(!replacement) {
                continue;
            }
            auto offset = static_cast<std::uint32_t>(replacement->getOffset());
            auto length = static_cast<std::uint32_t>(replacement->getLength());
            results.missing.push_back({
                .range = item.range,
                .symbol = std::move(item.symbol),
                .spelling = std::move(item.spelling),
                .edit = TextReplacement{{offset, offset + length},
                                        replacement->getReplacementText().str()},
            });
        }
    }

    return results;
}

auto include_cleaner_diagnostics(const IncludeCleanerResults& results)
    -> std::vector<FileDiagnostic> {
    std::vector<FileDiagnostic> diagnostics;
    diagnostics.reserve(results.unused.size() + results.missing.size());
    for(const auto& item: results.unused) {
        diagnostics.push_back({
            .range = item.range,
            .level = DiagnosticLevel::Warning,
            .source = DiagnosticSource::Clice,
            .code = "unused-includes",
            .message = std::format("included header {} is not used directly", item.header),
        });
    }
    for(const auto& item: results.missing) {
        diagnostics.push_back({
            .range = item.range,
            .level = DiagnosticLevel::Note,
            .source = DiagnosticSource::Clice,
            .code = "missing-includes",
            .message = std::format("no header providing \"{}\" is directly included", item.symbol),
        });
    }
    return diagnostics;
}

}  // namespace clice::feature
