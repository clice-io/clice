---
issues: [clice#1175]
---

# Designators of overloaded calls

`{ .` as an argument of an overloaded call lists the fields of every aggregate an overload takes there

The designators written already leave out the overloads whose aggregate has no such field. An overload taking a pointer, beside one taking a reference, takes no designators.
