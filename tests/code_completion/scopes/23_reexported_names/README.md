# Names modules re-export

A header's name a module exports completes with the import of that module in a file using modules, and with the header's `#include` in any other

A module exports such a name with a using-declaration in the name's own namespace, or as an exported
declaration of a header its interface includes. A file that imports a module or is a module unit
takes the import of the module nearest it, the first by path among equally near ones; a partition of
the same module imports the partition, and a unit of the exporting module itself includes the
header. A using-declaration that brings the name into another namespace, as
`export using lib::global_function;` does at the global scope, exports it under a name the qualifier
does not reach: the header's `#include` comes instead.
