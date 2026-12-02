# Several instantiations

A template the code calls with several types completes the names every one of them has

Each name is listed with the overloads each type declares for it. Inside a
branch of an `if constexpr`, only the types that take the branch count. A
call written before the template counts as well as one after it; past eight
types, the first eight decide. On a pointer, or a class with an
`operator->`, what `->` reaches counts too, each item writing the `->`: a
name is shared only when every type reaches it through the same operator,
and a type that is neither a class nor a pointer to one shares nothing.
