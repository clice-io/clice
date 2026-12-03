# Scope an enum

An unscoped `enum` becomes an `enum class`, each use of its enumerators qualified with its name

A use already qualified is left alone, and so are the enumerators' own initializers. Comparing two of its values and switching over it with labels that all name it work the same once it is scoped.
