module clice;

import :feature.document_symbols;
import :feature.documentation;
import :feature.hierarchy;
import :feature.navigation;
import :feature.query;
import :feature.rename;
import :index.query.entries;
import :index.query.locate;
import :index.shard;
import :index.symbol;
import :index.query.text;
import :semantic.comment;
import :support.markup;
import :syntax.source_text;
import :vfs.file_system;
import :vfs.file_table;
import :vfs.path;

namespace clice::feature::query {

namespace {

std::string kind_name(SymbolKind kind) {
    return std::string(meta::enum_name(static_cast<SymbolKind::Kind>(kind), "Unknown"));
}

/// The 1-based lines a site spans, as the answers spell positions.
struct Lines {
    int start;
    int end;
};

Lines lines_of(const index::Site& site) {
    return {.start = static_cast<int>(site.begin.line) + 1,
            .end = static_cast<int>(site.end.line) + 1};
}

/// The file a path names in the index. An error for a path that is not a
/// file; nullopt (noted as unindexed) for one the index has no shard for.
Result<std::optional<Fid>> indexed_file(Context& ctx, const Spelling& path) {
    if(!fs::is_file(path)) {
        return std::unexpected(std::format("no such file: {}", path));
    }
    // Interning only names the file; whether the index holds a shard for
    // it is the shard fetch's answer.
    auto& files = ctx.query.file_table();
    auto file = files.intern(path);
    if(!ctx.query.project().shard(file)) {
        ctx.unindexed.emplace_back(files.display(file));
        return std::nullopt;
    }
    return file;
}

/// Anchor a query's paths. The file of a place, and the one holding an id's
/// entries, is one file, relative to the current directory or absolute as
/// the command's own path arguments are; false when the index holds no
/// shard for it, which the caller answers as not found with the file
/// noted. A path filter spelling a path names its file or directory by
/// identity, a relative one from the current directory.
Result<bool> anchor_paths(Context& ctx, index::Locator& query) {
    auto anchor = [&ctx](std::string& path) -> Result<bool> {
        Spelling spelled(path, ctx.cwd);
        auto file = indexed_file(ctx, spelled);
        if(!file) {
            return std::unexpected(file.error());
        }
        path = std::move(spelled).str();
        return file->has_value();
    };
    if(query.handle) {
        for(auto& path: query.paths) {
            if(auto anchored = anchor(path); !anchored || !*anchored) {
                return anchored;
            }
        }
        return true;
    }
    query.resolve_paths(ctx.cwd);
    return query.position ? anchor(query.position->path) : true;
}

/// The locator an answer names a symbol by: one only some files see is
/// anchored at the file of its site, which holds its entries.
std::string symbol_of(const index::IndexQuery::Located& located) {
    bool external = located.symbol.scope == index::SymbolScope::External;
    return index::symbol_locator(located.symbol.hash,
                                 external ? llvm::StringRef() : located.site.path);
}

/// What the symbol's documentation comment says, as markdown.
std::optional<std::string> documentation_of(Context& ctx,
                                            const index::IndexQuery::Located& located) {
    auto documentation = feature::documentation(ctx.query,
                                                located.symbol.hash,
                                                located.site.file,
                                                ctx.documentation);
    if(documentation.empty()) {
        return std::nullopt;
    }
    return present(documentation).as_markdown();
}

template <typename Entry>
Entry graph_entry(const index::IndexQuery::Located& located) {
    Entry entry{
        .name = located.symbol.display_name(),
        .kind = kind_name(located.symbol.kind),
        .file = std::string(located.site.path),
        .line = lines_of(located.site).start,
        .symbol = symbol_of(located),
    };
    if(!located.symbol.signature.empty()) {
        entry.signature = located.symbol.signature;
    }
    return entry;
}

SymbolEntry symbol_entry(Context& ctx, const index::IndexQuery::Located& located) {
    auto entry = graph_entry<SymbolEntry>(located);
    if(auto container = ctx.query.container_name(located.symbol.hash, located.site.file);
       !container.empty()) {
        entry.container = std::move(container);
    }
    return entry;
}

bool matches_filters(const index::IndexQuery& index,
                     const index::Locator& query,
                     const index::IndexQuery::Located& hit) {
    if(!query.kinds.empty() && !ranges::contains(query.kinds, hit.symbol.kind)) {
        return false;
    }
    if(query.handle || query.paths.empty()) {
        return true;
    }
    if(!hit.site.file.valid()) {
        return false;
    }
    auto path = index.file_table().resolve(hit.site.file);
    for(const auto& wanted: query.paths) {
        if(index::path_matches(wanted, path)) {
            return true;
        }
    }
    return false;
}

/// The symbols a locator names, a macro no file defines among them, held
/// to its filters: an id or a place names its symbols outright, which a
/// pattern's lookup filters itself. An id's paths name the file holding
/// its entries, no filter.
std::vector<index::IndexQuery::Located> located_by(Context& ctx, const index::Locator& query) {
    auto located = index::locate(ctx.query, query);
    if(located.empty()) {
        located = index::predefined_macros(ctx.query, query);
    }
    if(query.by_pattern()) {
        return located;
    }
    std::erase_if(located, [&](const index::IndexQuery::Located& hit) {
        return !matches_filters(ctx.query, query, hit);
    });
    return located;
}

/// The symbols a locator names; none is an unknown symbol. A locator
/// naming a file the index has no shard for answers as unknown and notes
/// the file.
Result<std::vector<index::IndexQuery::Located>> resolve(Context& ctx, index::Locator query) {
    auto anchored = anchor_paths(ctx, query);
    if(!anchored) {
        return std::unexpected(anchored.error());
    }
    auto candidates =
        *anchored ? located_by(ctx, query) : std::vector<index::IndexQuery::Located>();
    if(candidates.empty()) {
        return std::unexpected("symbol not found");
    }
    return candidates;
}

/// Several symbols where one is wanted: listed by place for the caller to
/// pick by locator.
std::unexpected<std::string> ambiguous(Context& ctx,
                                       llvm::ArrayRef<index::IndexQuery::Located> candidates) {
    for(auto& candidate: candidates) {
        ctx.candidates.push_back(symbol_entry(ctx, candidate));
    }
    ranges::sort(ctx.candidates, {}, [](const SymbolEntry& entry) {
        return std::tie(entry.file, entry.line, entry.symbol);
    });
    return std::unexpected(
        std::format("ambiguous: {} symbols match; name one by the `symbol` of a candidate",
                    candidates.size()));
}

/// Resolve a locator to exactly one symbol. A name none spells exactly
/// names none: its closest matches are listed for the caller to pick.
Result<index::IndexQuery::Located> resolve_unique(Context& ctx, index::Locator query) {
    std::optional<std::string> name;
    if(query.by_pattern() && query.mode == index::Locator::Mode::Fuzzy && !query.pattern.empty()) {
        name = query.pattern;
    }
    auto candidates = resolve(ctx, std::move(query));
    if(!candidates) {
        return std::unexpected(candidates.error());
    }
    if(name && ranges::none_of(*candidates, [&](const index::IndexQuery::Located& candidate) {
           return candidate.symbol.name == *name;
       })) {
        for(auto& candidate: *candidates) {
            ctx.candidates.push_back(symbol_entry(ctx, candidate));
        }
        return std::unexpected(
            std::format("no symbol is named `{}`; name one of the closest matches by its `symbol`",
                        *name));
    }
    if(candidates->size() > 1) {
        return ambiguous(ctx, *candidates);
    }
    return std::move(candidates->front());
}

/// Hold a name query to the whole name: a near match is no symbol to act
/// on, and a pattern names many. False for a pattern.
bool hold_to_whole_name(index::Locator& locator) {
    using Mode = index::Locator::Mode;
    if(!locator.by_pattern() || locator.mode == Mode::Exact) {
        return true;
    }
    if(locator.mode == Mode::Fuzzy) {
        locator.mode = Mode::Exact;
        return true;
    }
    return false;
}

/// Whether the symbols are the overloads of one scope. One of internal
/// linkage shares a scope only within its file — two units' `static`
/// helpers are no overload set.
bool one_overload_set(llvm::ArrayRef<const index::IndexQuery::Located*> symbols) {
    auto& first = *symbols.front();
    auto overloaded = [&](const index::IndexQuery::Located* located) {
        auto& symbol = located->symbol;
        return (symbol.kind == SymbolKind::Function || symbol.kind == SymbolKind::Method ||
                symbol.kind == SymbolKind::Operator) &&
               symbol.parent == first.symbol.parent;
    };
    auto internal = [](const index::IndexQuery::Located* located) {
        return located->symbol.scope != index::SymbolScope::External;
    };
    auto one_file = [&](const index::IndexQuery::Located* located) {
        return located->site.file == first.site.file;
    };
    return ranges::all_of(symbols, overloaded) &&
           (ranges::none_of(symbols, internal) || ranges::all_of(symbols, one_file));
}

/// The rename target of the symbols a locator names: one symbol's, or,
/// for a name the overloads of one scope spell, all of theirs — renamed
/// together, a call a template leaves open between them stays theirs.
Result<RenameTarget> target_of(Context& ctx, index::Locator locator) {
    if(!hold_to_whole_name(locator)) {
        return std::unexpected("a rename names its symbol by its whole name, not by a pattern");
    }
    // A place renames what the editor's rename there would.
    if(locator.position && locator.position->column) {
        auto anchored = anchor_paths(ctx, locator);
        if(!anchored) {
            return std::unexpected(anchored.error());
        }
        auto cursor = *anchored ? index::cursor_at(ctx.query, *locator.position)
                                : std::optional<index::IndexQuery::Cursor>();
        if(!cursor) {
            return std::unexpected("symbol not found");
        }
        auto renamed = rename_at(ctx.query, *cursor);
        if(!renamed) {
            return std::unexpected(renamed.error());
        }
        return std::move(renamed->target);
    }
    bool by_pattern = locator.by_pattern();
    auto candidates = resolve(ctx, std::move(locator));
    if(!candidates) {
        return std::unexpected(candidates.error());
    }
    // The first by place stands for an overload set.
    ranges::sort(*candidates, {}, [](const index::IndexQuery::Located& candidate) {
        return std::tie(candidate.site.path,
                        candidate.site.begin.line,
                        candidate.site.begin.column);
    });
    std::vector<RenameTarget> targets;
    for(auto& candidate: *candidates) {
        // A constructor of a class found, a macro's linked definition: the
        // target found renames it already.
        bool covered = false;
        for(const auto& known: targets) {
            if(ranges::any_of(known.group, [&](const index::IndexQuery::Located& member) {
                   return member.symbol.hash == candidate.symbol.hash;
               })) {
                covered = true;
                break;
            }
        }
        if(covered) {
            continue;
        }
        auto target = rename_target(ctx.query, candidate);
        if(!target) {
            if(candidates->size() == 1) {
                return std::unexpected(target.error());
            }
            return ambiguous(ctx, *candidates);
        }
        targets.push_back(std::move(*target));
    }
    if(targets.size() > 1) {
        llvm::SmallVector<const index::IndexQuery::Located*> roots;
        for(auto& target: targets) {
            roots.push_back(&target.symbol);
        }
        if(!by_pattern || !one_overload_set(roots)) {
            return ambiguous(ctx, *candidates);
        }
    }
    auto merged = std::move(targets.front());
    for(auto& other: views::drop(targets, 1)) {
        merged.group.append_range(other.group);
    }
    return merged;
}

/// In file and line order: what the index visits first decides no order.
void sort_by_place(std::vector<GraphEntry>& entries) {
    ranges::sort(entries, {}, [](const GraphEntry& entry) {
        return std::tie(entry.file, entry.line, entry.name, entry.symbol);
    });
}

std::vector<GraphEntry> graph_entries(llvm::ArrayRef<index::IndexQuery::Located> symbols) {
    std::vector<GraphEntry> entries;
    entries.reserve(symbols.size());
    for(auto& located: symbols) {
        entries.push_back(graph_entry<GraphEntry>(located));
    }
    sort_by_place(entries);
    return entries;
}

/// What a site's `via` says.
std::string via_of(index::SiteOrigin origin) {
    switch(origin) {
        case index::SiteOrigin::Written: return "";
        case index::SiteOrigin::Instantiation: return "instantiation";
        case index::SiteOrigin::Expansion: return "expansion";
    }
    std::unreachable();
}

std::vector<GraphEntry> graph_entries(llvm::ArrayRef<CallEdge> edges) {
    std::vector<GraphEntry> entries;
    entries.reserve(edges.size());
    for(auto& edge: edges) {
        auto& entry = entries.emplace_back(graph_entry<GraphEntry>(edge.symbol));
        // An edge is a call: only an instantiation makes one the written
        // code does not.
        bool instantiated = ranges::all_of(edge.sites, [](const index::Site& site) {
            return site.origin == index::SiteOrigin::Instantiation;
        });
        entry.via =
            via_of(instantiated ? index::SiteOrigin::Instantiation : index::SiteOrigin::Written);
    }
    sort_by_place(entries);
    return entries;
}

void append_document_symbols(const index::IndexQuery& query,
                             Fid file,
                             const index::IndexSource& source,
                             const llvm::DenseMap<std::uint32_t, index::SymbolHash>& declared,
                             llvm::ArrayRef<DocumentSymbol> symbols,
                             std::vector<DocumentSymbolEntry>& out) {
    for(const auto& symbol: symbols) {
        auto hash =
            symbol.entity != 0 ? symbol.entity : declared.lookup(symbol.selection_range.begin);
        if(auto info = hash != 0 ? query.symbol_info(hash, file) : std::nullopt) {
            auto extent = source.site(symbol.range);
            auto name = source.site(symbol.selection_range);
            auto lines = lines_of(*extent);
            out.push_back({
                .name = symbol.name,
                .kind = kind_name(symbol.kind),
                .start_line = lines.start,
                .end_line = lines.end,
                .symbol = symbol_of({.symbol = *info, .site = *name, .extent = *extent}),
            });
        }
        append_document_symbols(query, file, source, declared, symbol.children, out);
    }
}

}  // namespace

Result<SymbolSearchResult> symbol_search(Context& ctx, llvm::StringRef text, std::size_t limit) {
    auto query = index::Locator::parse(text);
    if(!query) {
        return std::unexpected(query.error());
    }
    SymbolSearchResult result;
    auto anchored = anchor_paths(ctx, *query);
    if(!anchored) {
        return std::unexpected(anchored.error());
    }
    if(!*anchored) {
        return result;
    }
    auto located =
        query->by_pattern() ? index::search(ctx.query, *query, limit) : located_by(ctx, *query);
    located = index::every_definition(ctx.query, std::move(located));
    if(located.size() > limit) {
        located.resize(limit);
    }
    for(auto& hit: located) {
        result.symbols.push_back(symbol_entry(ctx, hit));
    }
    return result;
}

Result<ReadSymbolResult> read_symbol(Context& ctx, index::Locator locator) {
    auto resolved = resolve_unique(ctx, std::move(locator));
    if(!resolved) {
        return std::unexpected(resolved.error());
    }
    auto definition = index::declared_text(ctx.query,
                                           resolved->symbol.hash,
                                           resolved->site.file,
                                           RelationKind::Definition);
    if(!definition) {
        return std::unexpected("definition not found");
    }
    auto lines = lines_of(definition->extent);
    return ReadSymbolResult{
        .name = resolved->symbol.display_name(),
        .kind = kind_name(resolved->symbol.kind),
        .file = std::string(definition->extent.path),
        .start_line = lines.start,
        .end_line = lines.end,
        .documentation = documentation_of(ctx, *resolved),
        .text = std::move(definition->text),
        .symbol = symbol_of(*resolved),
    };
}

Result<DocumentSymbolsResult>
    document_symbols(Context& ctx,
                     const Spelling& path,
                     llvm::function_ref<const clang::LangOptions&(Fid file)> dialect) {
    auto file = indexed_file(ctx, path);
    if(!file) {
        return std::unexpected(file.error());
    }
    DocumentSymbolsResult result;
    if(!*file) {
        return result;
    }
    auto source = ctx.query.serving(**file);
    if(!source) {
        return result;
    }
    auto text = vfs::read_text(ctx.query.file_table().resolve(**file));
    if(!text) {
        return result;
    }
    // The outline the editor shows of a file it has not compiled; a
    // function's locals are no part of it.
    auto entries = index::extract_entries(*source->shard);
    auto resolve = [&](index::SymbolHash hash) {
        return ctx.query.symbol_info(hash, **file);
    };
    SourceText buffer(*text, dialect(**file));
    auto outline = feature::document_symbols(buffer, entries, resolve, {.locals = false});
    // The entry of a `#define` or a module declaration is where its symbol
    // is declared.
    llvm::DenseMap<std::uint32_t, index::SymbolHash> declared;
    for(const auto& decl: entries.decls) {
        if(auto info = resolve(decl.symbol);
           info && (info->kind == SymbolKind::Macro || info->kind == SymbolKind::Module)) {
            declared.try_emplace(decl.range.begin, decl.symbol);
        }
    }
    append_document_symbols(ctx.query, **file, *source, declared, outline, result.symbols);
    return result;
}

Result<DefinitionResult> definition(Context& ctx, index::Locator locator) {
    auto resolved = resolve_unique(ctx, std::move(locator));
    if(!resolved) {
        return std::unexpected(resolved.error());
    }
    DefinitionResult result{
        .name = resolved->symbol.display_name(),
        .kind = kind_name(resolved->symbol.kind),
        .symbol = symbol_of(*resolved),
        .documentation = documentation_of(ctx, *resolved),
    };
    // A symbol nothing defines answers with its declaration, as the
    // editor's go-to-definition does, and so does one a definition of no
    // text of its own defines (what an @synthesize synthesizes): with that
    // definition's place when nothing declares it.
    auto hash = resolved->symbol.hash;
    auto anchor = resolved->site.file;
    auto definition = index::declared_text(ctx.query, hash, anchor, RelationKind::Definition);
    auto defined = definition.has_value();
    if(!definition) {
        definition = index::declared_text(ctx.query, hash, anchor, RelationKind::Declaration);
    }
    auto entry = [](const index::Site& extent, std::string text) {
        auto lines = lines_of(extent);
        return LocationEntry{
            .file = std::string(extent.path),
            .start_line = lines.start,
            .end_line = lines.end,
            .text = std::move(text),
        };
    };
    if(!definition) {
        // A macro no file defines names where it comes from.
        if(!resolved->site.file.valid()) {
            result.definition = entry(resolved->site, "");
        } else if(auto site = ctx.query.first_site(hash, anchor, RelationKind::Definition)) {
            result.definition = entry(*site, "");
        }
        return result;
    }
    if(defined) {
        for(auto& other: ctx.query.definitions(hash, anchor)) {
            if(index::site_key(other.extent) == index::site_key(definition->extent)) {
                continue;
            }
            if(auto text = ctx.query.serving_text(other.extent.file)) {
                auto range = other.extent.range;
                result.other_definitions.push_back(
                    entry(other.extent, text->substr(range.begin, range.length())));
            }
        }
    }
    result.definition = entry(definition->extent, std::move(definition->text));
    // Several definitions answer in the order of their places, whichever
    // unit's index merged first.
    if(auto& others = result.other_definitions; !others.empty()) {
        others.push_back(std::move(*result.definition));
        ranges::sort(others, {}, [](const LocationEntry& place) {
            return std::tie(place.file, place.start_line);
        });
        result.definition = std::move(others.front());
        others.erase(others.begin());
    }
    return result;
}

Result<ReferencesResult> references(Context& ctx,
                                    index::Locator locator,
                                    bool include_declaration) {
    auto resolved = resolve_unique(ctx, std::move(locator));
    if(!resolved) {
        return std::unexpected(resolved.error());
    }
    ReferencesResult result{
        .name = resolved->symbol.display_name(),
        .kind = kind_name(resolved->symbol.kind),
        .symbol = symbol_of(*resolved),
    };
    index::IndexQuery::Cursor cursor{.symbols = {resolved->symbol.hash}, .site = resolved->site};
    auto sites = feature::references(ctx.query, cursor, include_declaration);
    auto contexts = index::context_lines(ctx.query, sites);
    auto functions = enclosing_functions(ctx.query, sites);
    assert(ranges::size(sites) == ranges::size(contexts) &&
           ranges::size(sites) == ranges::size(functions));
    for(auto [site, context, function]: views::zip(sites, contexts, functions)) {
        ReferenceEntry entry{
            .file = std::string(site.path),
            .line = lines_of(site).start,
            .context = std::move(context),
            .via = via_of(site.origin),
        };
        if(!function.empty()) {
            entry.function = std::move(function);
        }
        result.references.push_back(std::move(entry));
    }
    result.total = static_cast<int>(result.references.size());
    return result;
}

PlannedRename rename(Context& ctx,
                     llvm::ArrayRef<RenameRequest> requests,
                     const RenameScope& scope) {
    PlannedRename planned;
    auto& result = planned.result;
    std::vector<Renaming> renamings;
    // The answer's entry of each renaming.
    std::vector<std::size_t> entries;
    for(auto& request: requests) {
        auto& entry = result.renames.emplace_back(RenameEntry{
            .line = request.line,
            .locator = request.text,
            .new_name = request.new_name,
        });
        auto target = target_of(ctx, request.locator);
        if(!target) {
            entry.error = std::move(target.error());
            if(!ctx.candidates.empty()) {
                entry.candidates = std::exchange(ctx.candidates, {});
            }
            continue;
        }
        auto& symbol = target->symbol.symbol;
        entry.name = symbol.display_name();
        entry.kind = kind_name(symbol.kind);
        entry.symbol = symbol_of(target->symbol);
        entries.push_back(result.renames.size() - 1);
        renamings.push_back({.target = std::move(*target), .new_name = request.new_name});
    }

    planned.plan = plan_renames(ctx.query, ctx.query.file_table(), renamings, scope);

    auto& plans = planned.plan.plans;
    std::set<std::string> stale;
    std::set<std::tuple<std::string, std::uint32_t, std::string>> noted;
    for(std::size_t i = 0; i < plans.size(); i += 1) {
        auto& plan = plans[i];
        auto& entry = result.renames[entries[i]];
        entry.edits = static_cast<int>(plan.edits.size());
        entry.conflicts = plan.conflicts;
        entry.conflicts.insert(entry.conflicts.end(), plan.outside.begin(), plan.outside.end());
        entry.warnings = plan.warnings;
        stale.insert(plan.stale.begin(), plan.stale.end());
        for(auto& note: plan.unconfirmed) {
            if(!noted.insert({note.site.path, note.site.range.begin, plan.old_name}).second) {
                continue;
            }
            result.unconfirmed.push_back({
                .file = note.site.path,
                .line = static_cast<int>(note.site.begin.line) + 1,
                .column = static_cast<int>(note.site.begin.column) + 1,
                .name = plan.old_name,
                .reason = note.reason,
                .text = note.line,
            });
        }
    }
    ranges::sort(result.unconfirmed, [](const RenameNoteEntry& lhs, const RenameNoteEntry& rhs) {
        return std::tie(lhs.file, lhs.line, lhs.column, lhs.name) <
               std::tie(rhs.file, rhs.line, rhs.column, rhs.name);
    });
    for(auto& [edit, owner]: planned.plan.edits) {
        auto& site = edit.site;
        if(result.files.empty() || result.files.back().file != site.path) {
            result.files.push_back({.file = site.path});
        }
        result.files.back().edits.push_back({
            .line = static_cast<int>(site.begin.line) + 1,
            .column = static_cast<int>(site.begin.column) + 1,
            .name = plans[owner].old_name,
            .new_name = plans[owner].new_name,
        });
    }
    result.conflicts = planned.plan.conflicts;
    result.stale.assign(stale.begin(), stale.end());
    return planned;
}

Result<CallGraphResult> call_graph(Context& ctx, index::Locator locator, CallGraphOptions options) {
    auto resolved = resolve_unique(ctx, std::move(locator));
    if(!resolved) {
        return std::unexpected(resolved.error());
    }
    auto graph =
        feature::call_graph(ctx.query, resolved->symbol.hash, resolved->site.file, options);
    return CallGraphResult{
        .root = graph_entry<GraphEntry>(*resolved),
        .callers = graph_entries(graph.callers),
        .callees = graph_entries(graph.callees),
    };
}

Result<std::vector<index::SymbolHash>> declaration(Context& ctx, index::Locator locator) {
    if(!hold_to_whole_name(locator)) {
        return std::unexpected("a declaration is named by its whole name, not by a pattern");
    }
    bool by_pattern = locator.by_pattern();
    auto candidates = resolve(ctx, std::move(locator));
    if(!candidates) {
        return std::unexpected(candidates.error());
    }
    std::erase_if(*candidates, [](const index::IndexQuery::Located& candidate) {
        return candidate.symbol.kind == SymbolKind::Macro;
    });
    if(candidates->empty()) {
        return std::unexpected("the name spells only a macro, not a declaration");
    }
    llvm::SmallVector<const index::IndexQuery::Located*> symbols;
    for(auto& candidate: *candidates) {
        symbols.push_back(&candidate);
    }
    if(symbols.size() > 1 && (!by_pattern || !one_overload_set(symbols))) {
        return ambiguous(ctx, *candidates);
    }
    std::vector<index::SymbolHash> hashes;
    for(auto& candidate: *candidates) {
        hashes.push_back(candidate.symbol.hash);
    }
    return hashes;
}

Result<std::vector<index::IndexQuery::Located>> named_symbols(Context& ctx,
                                                              index::Locator locator) {
    hold_to_whole_name(locator);
    return resolve(ctx, std::move(locator));
}

Result<ImplementationResult> implementation(Context& ctx, index::Locator locator) {
    auto resolved = resolve_unique(ctx, std::move(locator));
    if(!resolved) {
        return std::unexpected(resolved.error());
    }
    return ImplementationResult{
        .root = graph_entry<GraphEntry>(*resolved),
        .implementations = graph_entries(
            feature::implementation(ctx.query, resolved->symbol.hash, resolved->site.file)),
    };
}

Result<TypeHierarchyResult> type_hierarchy(Context& ctx,
                                           index::Locator locator,
                                           TypeHierarchyOptions options) {
    auto resolved = resolve_unique(ctx, std::move(locator));
    if(!resolved) {
        return std::unexpected(resolved.error());
    }
    auto hierarchy =
        feature::type_hierarchy(ctx.query, resolved->symbol.hash, resolved->site.file, options);
    return TypeHierarchyResult{
        .root = graph_entry<GraphEntry>(*resolved),
        .supertypes = graph_entries(hierarchy.supertypes),
        .subtypes = graph_entries(hierarchy.subtypes),
    };
}

}  // namespace clice::feature::query
