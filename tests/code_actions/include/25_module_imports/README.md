# Imports for module names

A name only a module declares offers the module's import, and a file using modules imports a header's name that a module exports

The standard library's names come with `import std;` where the project builds the `std` module, and
a header's name another module re-exports with that module's import; a file using no modules
includes the header instead. An unqualified C name (`printf`) takes its header everywhere: `std`
exports nothing of the global namespace.
