---
issues: [clice#1162]
---

# Define in the implementation unit

A module interface's declaration can be defined in an implementation unit of its module, and a definition there can move its body to one

The definition goes into the implementation unit's block of the function's namespace, else at its end. The interface keeps the declaration and its default arguments, and a deduced return type is spelled out in both places. With an implementation unit beside it, the interface takes no private module fragment.
