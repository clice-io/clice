# IWYU pragmas

IWYU pragma comments control which headers are kept and which public headers provide a symbol

`// IWYU pragma: keep`, `begin_keep`/`end_keep`, `always_keep`, `private, include`, and `export` are respected, and headers providing macros referenced in `#ifdef` checks are kept.
