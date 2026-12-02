---
issues: [clice#1162]
---

# Declare in the interface

A function an implementation unit defines can be declared, exported, in an interface unit of its module

The declaration goes into the interface's block of the function's namespace, the last one past what the declaration names, else at the end of its purview; the default arguments move to it, and a deduced return type is spelled out in both places. A function the implementation unit alone can see, or whose signature names what the interface does not see, is not offered.
