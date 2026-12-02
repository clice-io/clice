---
issues: [clangd#698]
---

# Extract statements into a function

Selected statements become a function declared before the enclosing one, and a call replaces them

What the statements read of the enclosing function become parameters, in the order they are declared: a number or a pointer is passed by value, anything else by reference to const, and what the statements write by reference.
