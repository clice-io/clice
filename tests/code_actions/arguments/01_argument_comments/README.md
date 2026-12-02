---
issues: [clangd#1971]
---

# Argument name comments

A call's arguments get a `/*name=*/` comment from the names of the parameters they pass

An argument already commented, or one spelling the parameter's own name, is left alone; so are the default arguments the call leaves out.
