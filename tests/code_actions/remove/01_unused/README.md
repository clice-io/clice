---
issues: [clangd#2580, clangd#448]
---

# Remove an unused function

A function nothing uses is removed with every declaration and definition of it, the comments above them included

The action is offered on the function's name, in a declaration or the definition. Declarations and definitions in other files go too, as the project's index places them.
