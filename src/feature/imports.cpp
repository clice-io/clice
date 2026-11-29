module clice;

import :feature.imports;
import :index.project_index;
import :index.query;
import :index.symbol;
import :syntax.dependency_graph;

namespace clice::feature {

ModuleReach module_reach(const index::IndexQuery& query,
                         const DependencyGraph& graph,
                         Fid file,
                         const index::SymbolInfo& symbol,
                         Fid declared) {
    auto declaring = declared.valid() ? graph.module_of(declared) : llvm::StringRef();
    if(!declaring.empty() && index::has_flag(symbol.flags, index::SymbolFlags::Exported)) {
        return {.module = declaring.str(), .in_header = false};
    }
    llvm::SmallVector<Fid, 2> exporting;
    query.project().for_each_file(symbol.hash, index::SymbolFiles::Exporting, [&](Fid unit) {
        if(!graph.module_of(unit).empty()) {
            exporting.push_back(unit);
        }
    });
    ModuleReach reach{.in_header = declaring.empty()};
    if(!exporting.empty()) {
        reach.module = graph.module_of(nearest_provider(query.file_table(), exporting, file)).str();
    }
    return reach;
}

ModuleReach standard_reach(const DependencyGraph& graph) {
    return {.module = graph.lookup_module("std").empty() ? "" : "std"};
}

bool uses_modules(clang::ASTContext& context, bool named_module) {
    auto imports = [](const clang::Decl* decl) {
        return llvm::isa<clang::ImportDecl>(decl) && !decl->isImplicit();
    };
    return context.getLangOpts().CPlusPlusModules &&
           (named_module ||
            ranges::any_of(context.getTranslationUnitDecl()->noload_decls(), imports));
}

std::optional<std::string> import_line(const ModuleReach& reach, const Importer& importer) {
    if(reach.module.empty() || (reach.in_header && !importer.uses_modules)) {
        return std::nullopt;
    }
    auto [primary, partition] = llvm::StringRef(reach.module).split(':');
    if(primary != llvm::StringRef(importer.module).split(':').first) {
        return std::format("import {};\n", primary);
    }
    if(!partition.empty() && reach.module != importer.module) {
        return std::format("import :{};\n", partition);
    }
    return std::nullopt;
}

}  // namespace clice::feature
