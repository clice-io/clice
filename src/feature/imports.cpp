module clice;

import :command.file_kind;
import :compile.compilation;
import :feature.imports;
import :index.project_index;
import :index.query;
import :index.symbol;
import :syntax.dependency_graph;
import :syntax.lexical_scan;

namespace clice::feature {

ModuleReach module_reach(const index::IndexQuery& query,
                         const DependencyGraph& graph,
                         Fid file,
                         const index::SymbolInfo& symbol,
                         Fid declared) {
    auto& project = query.project();
    auto declaring = declared.valid() ? graph.module_of(declared) : llvm::StringRef();
    // A module unit may define what a header declares (a C function in its
    // purview): the header still brings it.
    bool header = false;
    bool recorded =
        project.for_each_file(symbol.hash, index::SymbolFiles::Declaring, [&](Fid other) {
            header = header || is_header_path(query.file_table().resolve(other));
        });
    ModuleReach reach{.module_only = recorded ? !header : !declaring.empty()};
    if(!declaring.empty() && index::has_flag(symbol.flags, index::SymbolFlags::Exported)) {
        reach.module = declaring.str();
        return reach;
    }
    llvm::SmallVector<Fid, 2> exporting;
    project.for_each_file(symbol.hash, index::SymbolFiles::Exporting, [&](Fid unit) {
        if(!graph.module_of(unit).empty()) {
            exporting.push_back(unit);
        }
    });
    if(!exporting.empty()) {
        reach.module = graph.module_of(nearest_provider(query.file_table(), exporting, file)).str();
    }
    return reach;
}

ModuleReach standard_reach(const DependencyGraph& graph) {
    return {.module = graph.lookup_module("std").empty() ? "" : "std"};
}

bool is_module_unit(CompilationUnit& unit) {
    return unit.is_named_module() &&
           ranges::any_of(unit.focus_file().lexical().modules, [](const auto& module) {
               return module.kind == LexicalInfo::ModuleDeclaration::Kind::Declaration;
           });
}

std::optional<Importer> importer_of(CompilationUnit& unit) {
    bool named = is_module_unit(unit);
    if(!unit.lang_options().CPlusPlusModules || (unit.is_named_module() && !named)) {
        return std::nullopt;
    }
    auto imports = [](const clang::Decl* decl) {
        return llvm::isa<clang::ImportDecl>(decl) && !decl->isImplicit();
    };
    return Importer{
        .uses_modules =
            named ||
            ranges::any_of(unit.context().getTranslationUnitDecl()->noload_decls(), imports),
        .module = named ? unit.module_name().str() : "",
    };
}

std::optional<std::string> import_line(const ModuleReach& reach, const Importer& importer) {
    if(reach.module.empty() || (!reach.module_only && !importer.uses_modules)) {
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
