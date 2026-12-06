module clice;

import :command.file_kind;
import :index.project_index;
import :index.query;
import :index.query.reach;
import :index.shard;
import :index.symbol;
import :semantic.symbol;
import :syntax.dependency_graph;
import :vfs.file_table;

namespace clice::index {

llvm::SmallVector<Fid, 2> declaring_headers(const IndexQuery& query, SymbolHash symbol, Fid file) {
    llvm::SmallVector<Fid, 2> headers;
    auto add = [&](Fid header, llvm::StringRef path) {
        if(header.valid() && header != file && is_header_path(path) &&
           !is_context_header_path(path) && !ranges::contains(headers, header)) {
            headers.push_back(header);
        }
    };
    if(auto located = query.resolve(symbol, file)) {
        add(located->site.file, located->site.path);
    }
    for(auto kind: {RelationKind::Declaration, RelationKind::Definition}) {
        for(const auto& site: query.sites(symbol, file, kind)) {
            add(site.file, site.path);
        }
    }
    return headers;
}

ModuleReach module_reach(const IndexQuery& query,
                         const DependencyGraph& graph,
                         Fid file,
                         const SymbolInfo& symbol,
                         Fid declared) {
    ModuleReach reach;
    auto declaring = (declared.valid() && !graph.is_std_module(declared))
                         ? graph.module_of(declared)
                         : llvm::StringRef();
    if(!declaring.empty() && has_flag(symbol.flags, SymbolFlags::Exported)) {
        reach.module = declaring.str();
    } else {
        llvm::SmallVector<Fid, 2> exporting;
        auto& project = query.project();
        project.for_each_file(symbol.hash, SymbolFiles::Exporting, [&](Fid unit) {
            // The files keep a variant no command compiles any more until
            // its shard is compacted: the live entries say what it exports.
            auto* shard = project.shard(unit);
            if(!graph.module_of(unit).empty() && !graph.is_std_module(unit) && shard &&
               shard->has_relation(symbol.hash, RelationKind::Export)) {
                exporting.push_back(unit);
            }
        });
        if(!exporting.empty()) {
            reach.module =
                graph.module_of(nearest_provider(query.file_table(), exporting, file)).str();
        }
    }
    // A module unit may define what a header declares (a C function in its
    // purview): the header still brings it.
    if(!reach.module.empty()) {
        reach.module_only = declaring_headers(query, symbol.hash, file).empty();
    }
    return reach;
}

ModuleReach standard_reach(const DependencyGraph& graph) {
    bool explicit_std = ranges::any_of(graph.lookup_module("std"),
                                       [&](Fid file) { return !graph.is_std_module(file); });
    return {.module = explicit_std ? "std" : ""};
}

}  // namespace clice::index
