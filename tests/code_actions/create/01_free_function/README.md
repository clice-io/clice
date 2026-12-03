---
issues: [clangd#467]
---

# Declare a called function

A call to a function nothing declares offers its declaration, its parameter types taken from the arguments

The declaration goes before the function holding the call, in the same namespace. A parameter is named after the variable passed to it, and a class is taken by reference to `const`. The return type comes from the use: `void` for a call standing alone, the type of the variable it initializes, `bool` for a condition, the return type of the function returning it. Where the use does not tell, as for `auto made = make();`, nothing is offered; nor where the file declares the function after the call, whose declaration is the one to move up.
