---
issues: [clangd#467]
---

# Declare a called method

A call of a method the class lacks offers its declaration in the class

The method is `const` when called on a `const` object. It is declared under `public:` when called from outside the class, under `private:` when the class's own methods call it, and goes into the class's header when the class is defined there.
