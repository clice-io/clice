---
issues: [clangd#2454]
---

# Declare a defined member

A member function defined out of its class, which declares no such member, can be declared in the class

The declaration goes into the class, public or private, wherever the class is written, and the default arguments move to it.
