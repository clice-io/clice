# Include cleaner quick fixes

Quick fixes remove unused includes, add IWYU keep pragmas, or insert missing direct includes

Individual and batch actions ("Remove all unused includes", "Add all missing includes", and "Fix all includes") respect `[code_completion]` delimiter rules and `.clang-format` include categories, and are kept out of `source.fixAll` so saving never deletes headers automatically.
