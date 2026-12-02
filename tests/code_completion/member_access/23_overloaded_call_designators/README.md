---
issues: [clice#1175]
---

# Designators of overloaded calls

`{ .` as an argument of an overloaded call lists the fields of every aggregate an overload takes there

Where the aggregates are several, each field names the ones that have it. The designators written already leave out the aggregates without such a field, and an overload taking a pointer adds nothing: beside one taking a reference, the aggregate's fields are listed.
