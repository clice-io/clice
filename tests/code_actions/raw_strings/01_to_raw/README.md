# Escaped to raw string

A string literal with simple escape sequences becomes a raw string literal holding the same characters

A `\n` becomes a line break and a `\t` a tab inside the raw literal, and `\\`, `\"`, `\'` and `\?` lose their backslash. A literal without escapes is left alone, and so is one with any other escape: a numeric or universal character, a `\r`, a line splice.
