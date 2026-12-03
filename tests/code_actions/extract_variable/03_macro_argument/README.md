---
issues: [clangd#1197]
---

# Inside macro arguments

An expression in a macro's argument is extracted to before the statement invoking the macro

The macro must use the argument once and neither stringize nor paste it, as `ADD` does here; where `MAX` evaluates it twice, or `CHECK` prints it, the variable would change what the program does.
