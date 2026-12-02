---
issues: [clangd#454]
---

# Parameter into a member

A constructor's parameter becomes a member of the class, initialized from it in the member initializer list

A parameter taken by value or by rvalue reference is moved into the member when nothing else reads it and its class moves, else copied; one taken by reference to `const` is copied, and a scalar too. The member goes at the end of the class, under `private:` in a `class`, and follows the class's naming convention for its fields: a trailing `_` or a leading `m_`. The action is left out where the member would break what the class does now: construction from the parameter, its other constructors, its copies and assignments.
