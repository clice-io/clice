---
issues: [clangd#445]
---

# Move bodies to the source

A function defined in a header can move its body to the source file the header is compiled with

The header keeps the declaration, with its default arguments; a deduced return type is spelled out in both places. The definition goes after the class's other definitions in the source file, else into the source file's block of the function's namespace, else at its end. Templates, inline functions and functions other files cannot see keep their bodies in the header.
