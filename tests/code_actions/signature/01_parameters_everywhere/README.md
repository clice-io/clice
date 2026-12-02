---
issues: [clangd#460]
---

# Change a signature

Parameters edited in one declaration reach the function's other declarations and every call in the project

Reorder, add, remove, rename or retype the parameters where the function is declared, then apply the action there before saving: the definition takes the new parameters, and each call passes its arguments in the new order. A new parameter takes its default argument at the calls, which leave it out where they can.
