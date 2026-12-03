# Sources mirroring the headers' directories

A header under `include/object/` finds its source under `lib/object/`, which includes it only through another header

A file of the same name elsewhere in the project counts when a compile
of one of the two reads the other, directly or through other headers:
`lib/object/error.cpp` reaches `include/object/error.h` through
`internal.h`. It reads `include/support/error.h` too, as near in the
directory tree as `lib/support/error.cpp`; of equally near files only
those whose directories end in the same names count, `support/` with
`support/`.
