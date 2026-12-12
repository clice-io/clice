// C designated initializer completion inside braced array initializers,
// preserving C's any-order designator filtering.
struct entry {
    const char* long_name;
    char short_name;
    int flags;
};

struct outer {
    struct entry entries[2];
};

struct wrapper {
    struct entry first;
    struct entry second;
};

typedef struct entry entries[2];

void use(void) {
    const struct entry options[] = {{ .long_name = "quiet", .sh§(const_array_prefix) }};
    const struct entry any_order[] = {{ .short_name = 'q', .§(c_any_order) }};
    const entries typed = {{ .§(typedef_array) }};
    struct entry grid[2][2] = {{{ .§(multidim_array) }}};
    struct entry pair[] = { { .long_name = "a" }, { .§(second_element) } };
    struct outer o = { .entries = {{ .§(member_array) }} };
    struct entry* lit = (struct entry[]){{ .§(compound_literal) }};
    struct entry indexed[] = { [0] = { .long_name = "a", .§(array_designator) } };
    struct entry indexed_2d[2][2] = { [0] = {{ .§(array_designator_2d) }} };
    const struct wrapper wrap = {{ .§(positional_nested_struct) }};
    struct entry bad[] = { .§(missing_inner_brace) };
}
