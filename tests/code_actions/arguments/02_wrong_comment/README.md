---
issues: [clangd#1971]
---

# Wrong argument comment

A `/*name=*/` comment naming another parameter than the one its argument passes offers a fix renaming it

The names compare as clang-tidy's `bugprone-argument-comment` compares them: ignoring case, and underscores at either end.
