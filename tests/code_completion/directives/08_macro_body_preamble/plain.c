struct Pair {
    int left;
    int right;
};

int c_helper(int v);

#define C_MACRO(arg)                                                                               \
    struct Pair p = {arg, 0};                                                                      \
    p.§(c_member)

#define C_GLOBAL(arg) c_hel§(c_global)

struct Outer {
    int a;
#define IN_C_STRUCT(x) struct Pair p = {x, 0}; p.§(in_c_struct)
};
