---
issues: [clangd#1067]
---

# Using-declarations for a directive

`using namespace` gives way to a using-declaration for each name of the namespace the file uses

A namespace used through the directive gets a namespace alias. The directive can also be removed with every name it brings qualified, as the next example shows. A using-declaration hides a function's overloads from outside the namespace, which the directive left visible.
