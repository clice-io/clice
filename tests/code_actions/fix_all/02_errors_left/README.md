---
issues: [clangd#1446]
---

# Errors are left alone

The fixes of errors are not applied with the others: each stays a quick fix to choose

An error's fix is the compiler's guess at what was meant. Here the correction of `totl` to `total` would compile, and could be another name than the one intended.
