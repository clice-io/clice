# Swap the operands

A binary operator's operands trade places, a relation turning into its mirror: `a < b` becomes `b > a`

Offered for the built-in operators whose operands commute or mirror, when neither operand calls or changes anything; never for `&&` and `||`, whose right operand runs only as the left one lets it. Parentheses keep the grouping where the moved operand would group the other way.
