---
issues: [clangd#1619]
---

# Drop redundant qualifiers

On a using-declaration, the qualifiers it makes redundant after it are removed

A name keeps its qualifier where another declaration closer to it would be found instead, and a function call keeps it where its arguments' namespaces may bring other overloads.
