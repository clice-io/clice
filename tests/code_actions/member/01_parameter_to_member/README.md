---
issues: [clangd#454]
---

# Parameter into a member

A constructor's parameter becomes a member of the class, initialized from it in the member initializer list

A class taken by value or by rvalue reference is moved into the member when nothing else reads it, else copied; one taken by reference to `const` is copied, and a scalar too. The member goes at the end of the class, under `private:` in a `class`, and follows the class's naming convention for its fields: a trailing `_` or a leading `m_`.
