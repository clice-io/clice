/// How a file reaches a name it does not see yet, as completion and the code
/// action adding an `#include` both offer it: the import of the module
/// exporting it, or the include of the header declaring it.

module clice:feature.imports;

import :compile.compilation;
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

    /// Only the import reaches it: a module unit declares it, no header.
    bool module_only = false;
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
    /// It is a unit of a named module or imports one.
    bool uses_modules = false;

    /// The module it is a unit of, `name` or `name:partition`; empty
    /// outside a named module.
    std::string module;
};

/// Whether the focus file of `unit` is a unit of a named module: a line
/// starting with `module` declares one only in a module unit, and a header
/// compiled in its includer's context is none, whatever the includer is.
bool is_module_unit(CompilationUnit& unit);

/// The focus file of `unit` as an importer, as far as the compile has
/// parsed it; none where its dialect has no named modules, or in a header a
/// module unit's compile includes, which takes no import.
std::optional<Importer> importer_of(CompilationUnit& unit);

/// The `import` line reaching what `reach` names from `importer`: for what
/// only the import reaches, or in a file using modules. None where the file
/// includes the header instead, or is a unit of that module itself.
std::optional<std::string> import_line(const ModuleReach& reach, const Importer& importer);

}  // namespace clice::feature
