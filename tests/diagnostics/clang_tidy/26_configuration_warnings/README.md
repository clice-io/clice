# Configuration warnings

clang-tidy's warnings about the `.clang-tidy` show on that file

A check enabled under a deprecated name, or an option value a check cannot read, is reported on the `.clang-tidy` at the line naming it, once however many open files read it, and the open files show their findings alone. The warnings follow the file as it is saved, and `suppress = ["clang-tidy-config"]` hides them.
