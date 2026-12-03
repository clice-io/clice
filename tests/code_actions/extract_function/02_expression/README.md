---
issues: [clangd#698]
---

# Expression into a function

A selected expression becomes a function returning its value, called where the expression was

An expression naming an object, rather than computing a value, is returned by reference.
