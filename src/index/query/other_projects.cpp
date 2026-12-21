module clice;

import :index.indexing.tu_index;
import :index.project_index;
import :index.query;
import :index.query.site;
import :index.shard;
import :semantic.symbol;
import :vfs.path;

namespace clice::index {

llvm::SmallVector<IndexQuery::Asked> IndexQuery::asked(SymbolHash symbol, Fid anchor) const {
    llvm::SmallVector<Asked> relevant{
        {this, symbol}
    };
    if(other_projects.empty()) {
        return relevant;
    }
    // Another project knows the same entity when it declares it in a file
    // this project declares it in: an unrelated project reusing the name
    // (the same symbol id) declares it elsewhere.
    auto declared = [&](const IndexQuery& from, SymbolHash hash) {
        std::vector<Site> sites;
        for(auto kind: {RelationKind::Declaration, RelationKind::Definition}) {
            sites.append_range(from.sites(hash, anchor, kind));
        }
        return sites;
    };
    auto own = declared(*this, symbol);
    auto info = symbol_info(symbol, anchor);
    llvm::SmallVector<Fid> files{anchor};
    for(auto& site: own) {
        files.push_back(site.file);
    }
    for(auto& other: other_projects) {
        if(ranges::any_of(declared(other, symbol),
                          [&](const Site& site) { return ranges::contains(files, site.file); })) {
            relevant.push_back({&other, symbol});
            continue;
        }
        // The same name at the same place: a file compiled under other
        // flags can hold another declaration there.
        auto same_name = [&](const Site& site) -> std::optional<SymbolHash> {
            auto cursor = other.symbol_at(site.file, site.range.begin);
            if(!info || !cursor || !covers(site, cursor->site)) {
                return std::nullopt;
            }
            for(auto candidate: cursor->symbols) {
                auto named = other.symbol_info(candidate, site.file);
                if(named && named->name == info->name && named->kind == info->kind) {
                    return candidate;
                }
            }
            return std::nullopt;
        };
        for(auto& site: own) {
            if(auto named = same_name(site)) {
                relevant.push_back({&other, *named});
                break;
            }
        }
    }
    return relevant;
}

const IndexQuery* IndexQuery::owner_of(Fid file) const {
    if(buffer_of(file)) {
        return this;
    }
    for(auto& other: other_projects) {
        if(other.buffer_of(file)) {
            return &other;
        }
    }
    return nullptr;
}

bool IndexQuery::answers_for(const IndexQuery& from, Fid file, llvm::ArrayRef<Asked> asked) const {
    auto* serving = owner_of(file);
    return !serving || serving == &from ||
           ranges::none_of(asked, [&](const Asked& source) { return source.query == serving; });
}

std::vector<Site> IndexQuery::gather(
    llvm::ArrayRef<SymbolHash> symbols,
    Fid anchor,
    llvm::function_ref<std::vector<Site>(const IndexQuery&, SymbolHash)> ask) const {
    std::vector<Site> sites;
    for(auto symbol: symbols) {
        auto asked = this->asked(symbol, anchor);
        for(auto& [from, named]: asked) {
            for(auto& site: ask(*from, named)) {
                if(answers_for(*from, site.file, asked)) {
                    sites.push_back(std::move(site));
                }
            }
        }
    }
    dedup_sites(sites);
    return sites;
}

std::vector<Fid> IndexQuery::unserved_definition_files(const Cursor& cursor) const {
    auto has_decl_relation = [](const Shard& shard, SymbolHash symbol) {
        bool found = false;
        for(auto kind: {RelationKind::Definition, RelationKind::Declaration}) {
            shard.relations_of(symbol, kind, [&](const Relation&) {
                found = true;
                return false;
            });
            if(found) {
                return true;
            }
        }
        return false;
    };

    auto collect_candidates = [&](const IndexQuery& view,
                                  SymbolHash symbol,
                                  Fid anchor,
                                  llvm::SmallDenseSet<Fid, 8>& out) {
        for(auto kind: {RelationKind::Definition, RelationKind::Declaration}) {
            view.for_each_disk_file(symbol, anchor, kind, [&](Fid file) {
                if(auto* shard = view.index.shard(file);
                   shard && has_decl_relation(*shard, symbol)) {
                    out.insert(file);
                }
            });
        }
        auto scan_tu = [&](const TUIndex& state) {
            if(!state.loaded()) {
                return;
            }
            for(auto i: state.sections_naming(symbol)) {
                if(has_decl_relation(state.section_shard(i), symbol)) {
                    out.insert(
                        view.files.intern(Spelling::absolute(state.path(state.section_path(i)))));
                }
            }
        };
        llvm::SmallPtrSet<const TUIndex*, 4> seen_preambles;
        for(auto& buffer: view.open) {
            if(buffer.index) {
                scan_tu(*buffer.index);
            }
            if(buffer.preamble && seen_preambles.insert(buffer.preamble.get()).second) {
                scan_tu(*buffer.preamble);
            }
        }
    };

    std::vector<Fid> unserved;
    llvm::SmallDenseSet<Fid, 8> seen_unserved;
    auto anchor = cursor.site.file;
    for(auto symbol: cursor.symbols) {
        llvm::SmallDenseSet<Fid, 8> own_files;
        own_files.insert(anchor);
        collect_candidates(*this, symbol, anchor, own_files);

        auto targets = asked(symbol, anchor);
        for(auto& other: other_projects) {
            if(ranges::any_of(targets, [&](const Asked& entry) { return entry.query == &other; })) {
                continue;
            }
            llvm::SmallDenseSet<Fid, 8> other_files;
            collect_candidates(other, symbol, anchor, other_files);
            if(ranges::any_of(other_files, [&](Fid file) { return own_files.contains(file); })) {
                targets.push_back({&other, symbol});
            }
        }

        for(auto& [from, named]: targets) {
            llvm::SmallDenseSet<Fid, 8> candidates;
            if(from == this && named == symbol) {
                candidates = own_files;
            } else {
                collect_candidates(*from, named, anchor, candidates);
            }
            for(auto file: candidates) {
                if(auto* owner = owner_of(file);
                   owner && !owner->serving(file) && seen_unserved.insert(file).second) {
                    unserved.push_back(file);
                }
            }
        }
    }
    return unserved;
}

}  // namespace clice::index
