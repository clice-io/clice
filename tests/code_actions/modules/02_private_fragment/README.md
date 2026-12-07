---
issues: [clice#1162]
---

# Define in the private fragment

A primary module interface that is its module's only unit can define its functions in its private module fragment

The fragment is opened at the end of the file when it has none; one it has takes the definition into its block of the function's namespace.
