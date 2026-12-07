---
issues: [clangd#653]
---

# Statements that return

Statements returning on every path move whole, and the call returns what the new function returns

The new function has the enclosing one's return type as written: an `auto` stays `auto`, so the type is deduced from the same expressions.
