# Calls stay computed once

An initializer that calls a function is inlined only into a single use in the next statement

Inlined anywhere else, the call would run more than once, or after code it ran before.
