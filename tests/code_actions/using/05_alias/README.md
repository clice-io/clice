---
issues: [clangd#1619]
---

# Use a type alias

On a type alias, each later spelling of the type it names is replaced by the alias

Only spellings of the same type, written the same way, are replaced: `geo::Grid<long>` stays.
