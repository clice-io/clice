# Angled headers and filters

Third-party angled headers, ignored header globs, and per-rule overrides control include checks

Setting `analyze_angled = true` checks non-standard-library `<...>` includes, `ignore` globs exclude matching headers from both unused and missing checks, and `[[rules]]` can turn `unused_includes` or `missing_includes` off for specific directories such as generated code.
