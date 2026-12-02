---
issues: [clangd#1446]
---

# Apply every fix

One action applies every fix the file's diagnostics carry, the compiler's and clang-tidy's, wherever the cursor is

It is the `source.fixAll` action an editor runs on save. A fix a note carries is left out, as clang-tidy's `--fix` leaves it: the unused using-declaration stays, whose removal its note offers.
