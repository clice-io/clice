# Dangling else

Braces whose removal would hand an `else` to an inner `if` stay

The `else` would then belong to the `if` the block ends with, and run in other cases than before. A block the `else` does not follow loses its braces as usual.
