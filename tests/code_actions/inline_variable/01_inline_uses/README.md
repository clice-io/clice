---
issues: [clangd#446]
---

# Inline a variable

A local variable's uses are replaced by its initializer, and its declaration is removed

The action is offered on the declaration and on any use. An initializer that calls nothing can replace any number of uses while nothing it reads changes; parentheses keep its operators together where it lands.
