# Remove using namespace

`using namespace` is removed and each name it brings into its scope is qualified

A directive in a block reaches the rest of that block only. The removal is not offered where a name cannot take the qualifier: a dependent call, a literal operator, or a name a macro writes. Operators stay as they are, found through their operands' namespaces.
