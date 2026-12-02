# Remove using namespace

`using namespace` is removed and each name it brings into its scope is qualified

A directive in a block reaches the rest of that block only. The removal is not offered where qualifying would change what a name means: a call whose arguments' namespaces may find other overloads in a template, an operator only the directive finds, a literal operator, or a name a macro writes.
