---
issues: [clangd#996]
---

# Nested function definition

A function definition written in another function's body, which the language rejects, can move out before that function or become a lambda

Moving it out is offered while its text names nothing of the function around it, and its name is free there. The lambda captures by reference what it names of the scope it stands in, and is offered unless the function calls itself, which a lambda cannot do by its name.
