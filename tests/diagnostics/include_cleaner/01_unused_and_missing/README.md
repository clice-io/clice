# Unused and missing includes

Unused includes are dimmed and missing direct includes are flagged at their first use

With `[diagnostics.include_cleaner]` enabled, headers included without any direct reference are marked unnecessary, and symbols used through transitive includes are reported once at their first reference. The file's own associated header is kept, and diagnostics update as you edit.
