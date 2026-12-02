---
issues: [clangd#445]
---

# Move bodies into declarations

A definition in a source file can move its body into the declaration it defines, in the class or in the header

The declaration takes the names the definition gives the parameters, and a function a header defines out of its class becomes `inline`. A body that uses what the header does not see — a function the source file declares, a name a using-directive there brings in — stays where it is.
