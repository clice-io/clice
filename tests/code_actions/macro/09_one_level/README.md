---
issues: [clangd#820]
---

# Expand a macro one level

A macro invocation can also be replaced by its own body alone, the macros that body invokes left as written

The arguments are put in as written, stringized and pasted as the body says. The text stays on one line, spaced as the definition and the arguments are, without the project's formatting: a line break would change the line a nested macro's `__LINE__` reports, a space the string its `#` makes. The action is not offered where expanding the arguments first, as the preprocessor does, would give other code.
