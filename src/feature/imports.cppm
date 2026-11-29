/// How a file reaches a name it does not see yet, as completion and the code
/// action adding an `#include` both offer it: the import of the module
/// exporting it, or the include of the header declaring it.

module clice:feature.imports;

import :index.query;
import :index.symbol;
import :support.prelude;
import :syntax.dependency_graph;
import :vfs.ids;

namespace clice::feature {

/// The module whose import reaches a name.
struct ModuleReach {
    /// `name` or `name:partition`; empty when no import does.
    std::string module;

    /// No module unit declares it: a file not using modules includes the
    /// header declaring it.
    bool in_header = true;
};

/// How `file` reaches `symbol`, declared in `declared`, by an import: the
/// module of the module unit declaring and exporting it; else the module
/// nearest to `file` (nearest_provider) of those exporting it without
/// declaring it (index::SymbolFiles::Exporting).
ModuleReach module_reach(const index::IndexQuery& query,
                         const DependencyGraph& graph,
                         Fid file,
                         const index::SymbolInfo& symbol,
                         Fid declared);

/// How a file reaches a name of the standard library by an import: the
/// project's `std` module, when it builds one.
ModuleReach standard_reach(const DependencyGraph& graph);

/// The file a name is reached from, as its compile sees it.
struct Importer {
    /// It is a unit of a named module or imports one (uses_modules).
    bool uses_modules = false;

    /// The module it is a unit of, `name` or `name:partition`; empty
    /// outside a named module.
    std::string module;
};

/// Whether the file `context` compiles uses modules: it is a unit of a named
/// module (`named_module`) or imports one.
bool uses_modules(clang::ASTContext& context, bool named_module);

/// The `import` line reaching what `reach` names from `importer`: for what a
/// module unit alone declares, or in a file using modules. None where the
/// file includes the header instead, or is a unit of that module itself.
std::optional<std::string> import_line(const ModuleReach& reach, const Importer& importer);

}  // namespace clice::feature
