# Sources mirroring the headers' directories

A header under `include/object/` finds its source under `lib/object/`, which includes it only through another header

A file of the same name elsewhere in the project counts when one of the
two includes the other, or reads it through other headers from a
directory named as the other's: `lib/object/error.cpp` reaches
`include/object/error.h` through `internal.h`. It reads
`include/support/error.h` too, and `tools/driver/compiler.cpp` reads
`include/support/compiler.h`, both from directories of other names: no
counterparts, as the headers every source of a project reads are no
source's. Of the files including `include/support/error.h` as near as
`lib/support/error.cpp`, the ones in a directory of another name count no
more: `tools/check/error.cpp`.
