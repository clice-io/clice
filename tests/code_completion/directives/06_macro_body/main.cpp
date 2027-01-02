namespace io {

void println(const char* fmt, const char* name, int value);
void print(const char* text);
int flush();

}  // namespace io

struct Item {
    int count;
    int capacity();
};

template <typename T>
struct Box {
    T value;
    int size() const;
};

#define EXISTING_MACRO 42
#define EXISTING_FN(a) ((a) + 1)

inline int global_metric = 7;

// Qualified name inside a single-line function-like macro with trailing call
// arguments, `#x`, and `x` (issue #1094 shape).
#define DEBUG_LOG(my_val) io::§(qualified)println("%s = %d", #my_val, my_val)

// Multi-line macro with `\` continuations, `#x` before cursor, `##` pasting,
// and `__VA_OPT__`.
#define MULTI_LOG(label, ...)                                                                      \
    do {                                                                                           \
        const char* tag_##label = #label;                                                          \
        __VA_OPT__(io::flush();)                                                                   \
        io::§(multiline_qualified)                                                                 \
    } while(0)

// Member access and `.` -> `->` fix-it inside multi-line macro bodies.
#define INSPECT_ITEM(item_arg)                                                                     \
    Item local_item{};                                                                             \
    local_item.§(dot_member)

#define INSPECT_PTR(item_arg)                                                                      \
    Item local_item{};                                                                             \
    Item* local_ptr = &local_item;                                                                 \
    local_ptr.§(dot_to_arrow)

// Macro parameter, other macros, global symbols, and no internal synthetic leak
// when typing `_`.
#define USE_PARAMS(alpha_param, beta_param) alpha_§(param_name)
#define USE_EXISTING(x) EXISTING_§(other_macro)
#define NO_SYNTHETIC_LEAK(x) __clice§(no_synthetic_leak)

// Stringification `#param` manual completion lists only macro parameters.
#define STRINGIZE_PARAM(first_arg, second_arg) io::print(#fi§(stringize_param))
#define STRINGIZE_VARIADIC(first_arg, ...) io::print(#__VA_§(stringize_va))

// Type-parameter heuristic: `T` used as template type argument.
#define MAKE_BOX(T)                                                                                \
    Box<T> boxed{};                                                                                \
    boxed.§(type_param_member)

// Leading `::` global qualifier in object-like and function-like macros.
#define GLOBAL_OBJ ::io::§(global_obj_scope)
#define GLOBAL_FN(x) ::io::§(global_fn_scope)

// Fragment macro starting with an operator.
#define FRAGMENT_CMP(val_arg) == val_§(fragment_recovery)

// Keyword parameter is filtered without breaking synthetic parsing.
#define KEYWORD_PARAM(class, safe_arg) io::§(keyword_param)

// Enclosing scopes: class body, function body, extern "C", top-level
// declaration macros.
struct Holder {
    int member_field;
#define IN_CLASS(k) this->§(in_class)
#define IN_CLASS_NO_LEAK(k) this->__clice§(in_class_no_leak)
};

void caller(int outer_arg) {
    Item outer_item{};
#define IN_FUNC(inner_param) outer_item.§(in_func_local)
#define IN_FUNC_PARAM(inner_param) inner_§(in_func_param)
}

extern "C" {
#define IN_EXTERN_C(arg) io::§(in_extern_c)
}

#define OPEN_NS namespace custom_ns { io::§(top_level_ns)
#define DEF_GETTER(name) int get_##name() { return io::§(top_level_fn)

// Inactive `#if 0` branch stays silent.
#if 0
#define DEAD_MACRO(x) io::§(inactive_branch)
#endif
