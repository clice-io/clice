---
issues: [clangd#1877]
---

# Names from parameter comments

A parameter left unnamed takes its name from a comment written in its place, as many headers name them

`int /* depth */` names the parameter `depth`.
