---
issues: [clangd#2580]
---

# A used function stays

A function still used is not removed: the action says where it is used

An editor shows the reason when the action is asked for by name, as VS Code's refactoring menu does, and leaves the action out of the light bulb. Uses in other files are found through the project's index. A use that spells no name, such as an `alias` attribute naming the function, is not seen.
