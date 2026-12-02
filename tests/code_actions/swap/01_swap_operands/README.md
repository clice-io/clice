# Swap the operands

A binary operator's operands trade places, a relation turning into its mirror: `a < b` becomes `b > a`

Offered only where the swap keeps the meaning: for an operator whose operands commute or mirror, never `-`, `/`, `<=>` or `,`; where at most one operand changes anything the other could read; for `&&` and `||`, only between plain reads that cannot fail, as their right operand runs only as the left one lets it. An operand of a class or enumeration type keeps its place, as an operator a class overloads may not be symmetric, and the swapped one may find another overload. Parentheses keep the grouping where the moved operand would group the other way.
