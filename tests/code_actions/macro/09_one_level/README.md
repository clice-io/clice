---
issues: [clangd#820]
---

# Expand a macro one level

A macro invocation can also be replaced by its own body alone, the macros that body invokes left as written

The arguments are put in as written, not expanded first as the preprocessor does, and stringized and pasted as the body says.
