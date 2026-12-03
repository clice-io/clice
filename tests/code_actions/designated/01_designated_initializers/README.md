---
issues: [clangd#2559]
---

# Designated initializers

An aggregate's braced initializer names each member it initializes, and lists the members it leaves out, in declaration order

A member left out is written `.member = {}`, which initializes it as leaving it out did; one with a default member initializer stays out, as that initializer is what it takes. Offered in C++20 and later, and in C.
