# Default arguments

A call that leaves a parameter to its default keeps doing so where it can, and is passed the default where it no longer can

The default arguments stay on the declaration that writes them, and one written on the definition moves there. A new parameter needs a default for the calls to pass: write one, apply the action, then remove the default if you want, and the action passes it at every call. A default that names something is not copied to the calls, whose scope may see another.
