/// Where a symbol a file does not see comes from: the module whose import
/// reaches it, the headers declaring it.

module clice:index.query.reach;

import :index.query;
import :index.symbol;
import :support.prelude;
import :syntax.dependency_graph;
import :vfs.ids;

namespace clice::index {

/// The module whose import reaches a symbol.
struct ModuleReach {
    /// `name` or `name:partition`; empty when no import does.
    std::string module;

    /// Only the import reaches it: no header declares it (declaring_headers).
    bool module_only = false;

    /// Whether a file reaches it by the import rather than an include: only
    /// the import does, or the file uses modules.
    bool imported(bool uses_modules) const {
        return !module.empty() && (module_only || uses_modules);
    }
};

/// The headers an `#include` in `file` may bring `symbol` with: the one of
/// its canonical declaration, a definition when there is one, first, then
/// the others declaring or defining it; `file` itself, sources and context
/// headers left out.
llvm::SmallVector<Fid, 2> declaring_headers(const IndexQuery& query, SymbolHash symbol, Fid file);

/// How `file` reaches `symbol`, declared in `declared`, by an import: the
/// module of the module unit declaring and exporting it; else the module
/// nearest to `file` (nearest_provider) of those exporting it without
/// declaring it (SymbolFiles::Exporting).
ModuleReach module_reach(const IndexQuery& query,
                         const DependencyGraph& graph,
                         Fid file,
                         const SymbolInfo& symbol,
                         Fid declared);

/// How a file reaches a name of the standard library by an import: the
/// project's `std` module, when it builds one.
ModuleReach standard_reach(const DependencyGraph& graph);

}  // namespace clice::index
