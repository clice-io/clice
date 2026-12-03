---
issues: [clangd#1619]
---

# Drop redundant qualifiers

On a using-declaration, the qualifiers it makes redundant after it are removed

A class's qualifier stays: `Base::f()` calls no override. Where a declaration closer to a use has the same name, the name without its qualifier finds that one instead.
