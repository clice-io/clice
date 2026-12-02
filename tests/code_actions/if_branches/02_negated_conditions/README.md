# Negated conditions

The condition is negated in the shortest form that keeps its meaning

A leading `!` is dropped and a comparison of numbers or pointers turns into its opposite; `<` and the like of floating-point values stay under a `!`, since a NaN satisfies neither side. Any other condition is negated with a `!`, parenthesized when it needs it.
