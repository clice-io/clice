---
issues: [clice#1177]
---

# Members through a pointer

Inside a template, `.` on what an instantiation makes a pointer, or a class with an `operator->`, completes what `->` reaches, each item writing the `->`

Several instantiations share a name only when each reaches it through the same operator. A dependent object that resolves to a pointer in a template nothing instantiates completes the same way. With `dot_to_arrow` off, what `->` reaches is not offered.
