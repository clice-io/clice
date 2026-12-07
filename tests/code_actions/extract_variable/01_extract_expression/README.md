---
issues: [clangd#446]
---

# Extract a variable

A selected expression becomes a variable declared right before the statement that uses it

A value is copied into the variable; an object the expression names, such as an array element, is bound by reference, so that writing through the variable still writes the element.
