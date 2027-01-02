namespace io {

void println(const char* fmt, const char* name, int value);
void print(const char* text);
int flush();
int shadowed_fn();

}  // namespace io

struct Item {
    int count;
    int capacity();
    void reset();
    int operator+(int n);
};

enum Kind { kFirst, kSecond };

#define EXISTING_MACRO 42
#define EXISTING_FN(a) ((a) + 1)
#define shadowed_fn() 42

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

// Macro parameter (including in type contexts), other macros, and no internal
// synthetic leak when typing `_`.
#define USE_PARAMS(alpha_param, beta_param) alpha_§(param_name)
#define SHADOW_PARAM(shadowed_fn) (shadowed_§(shadow_param) + shadowed_fn)
#define CAST_PARAM(ArgType) static_cast<ArgT§(cast_param)>(0)
#define PASTED_NO_CORRUPT()                                                                        \
    Item local_item{};                                                                             \
    local_item.cap_ ## ac§(pasted_no_corrupt)
#define PASTED_LEFT_NO_CORRUPT()                                                                   \
    Item local_item{};                                                                             \
    local_item.cap§(pasted_left_no_corrupt) ## acity
#define USE_EXISTING(x) EXISTING_§(other_macro)
#define NO_SYNTHETIC_LEAK(x) __clice§(no_synthetic_leak)

// Stringification `#param` manual completion lists only macro parameters,
// works after string literals, and stays silent inside comments, string
// literals, and `#if 0`.
#define STRINGIZE_PARAM(first_arg, second_arg) io::print(#fi§(stringize_param))
#define STRINGIZE_AFTER_STR(filename) "error: " #fi§(stringize_after_str)
#define STRINGIZE_VARIADIC(first_arg, ...) io::print(#__VA_§(stringize_va))
#define COMMENT_STRINGIZE(first_arg) # /* fi§(comment_stringize) */
#define LITERAL_STRINGIZE(first_arg) # "fi§(literal_stringize)"

// Following `(` detection stops at macro end and follows `\` line splices.
void call_parenthesis_checks() {
#define NEXT_LINE_PAREN io::flu§(next_line_paren)
    (void)0;
#define SPLICED_PAREN(x)                                                                           \
    io::pri§(spliced_paren)                                                                        \
        (x)
}

// Leading `::` global qualifier in object-like and function-like macros.
#define GLOBAL_OBJ ::io::§(global_obj_scope)
#define GLOBAL_FN(x) ::io::§(global_fn_scope)

// Fragment macro starting with an operator.
#define FRAGMENT_CMP(val_arg) == val_§(fragment_recovery)

// Keyword parameter does not break synthetic parsing.
#define KEYWORD_PARAM(class, safe_arg) io::§(keyword_param)

// Enclosing scopes: class, aligned class, function, extern "C" block &
// function, extern "C++", trailing return type, template comparison.
struct Holder {
    int member_field;
#define IN_CLASS(k) this->§(in_class)
#define IN_CLASS_NO_LEAK(k) this->__clice§(in_class_no_leak)
    int trailing_field;
};

struct alignas(16) AlignedHolder {
    int aligned_field;
#define IN_ALIGNED_CLASS(k) this->§(in_aligned_class)
};

void caller(int outer_arg) {
    Item outer_item{};
#define IN_FUNC(inner_param) outer_item.§(in_func_local)
#define IN_FUNC_PARAM(inner_param) inner_§(in_func_param)
}

extern "C" {
#define IN_EXTERN_C(arg) io::§(in_extern_c)
}

extern "C" void extern_c_func(Item item) {
#define IN_EXTERN_C_FUNC(arg) item.§(in_extern_c_func)
}

extern "C++" {
#define IN_EXTERN_CXX(arg) io::§(in_extern_cxx)
}

auto trailing_enum_fn() -> enum Kind {
#define IN_TRAILING_ENUM_FN(k) io::§(in_trailing_enum_fn)
    return kFirst;
}

template <bool B = sizeof(int) < 8>
void angle_cmp_fn() {
    Item cmp_item{};
#define IN_ANGLE_CMP_FN(k) cmp_item.§(in_angle_cmp_fn)
}

template <int N, bool B = N < 8>
struct AngleCmpClass {
    int cmp_field;
#define IN_ANGLE_CMP_CLASS(k) this->§(in_angle_cmp_class)
};

struct CondBase {};
struct CondClass
#if 1
    : CondBase
#else
    : CondBase
#endif
{
    int cond_field;
#define IN_COND_CLASS(k) this->§(in_cond_class)
};

// Top-level declaration macros (bare) vs statement macros (wrapped).
#define OPEN_NS namespace custom_ns { io::§(top_level_ns)
#define OPEN_INLINE_NS inline namespace custom_inline_ns { io::§(inline_ns_macro)
#define DEF_GETTER(name) int get_##name() { return io::§(top_level_fn)
#define DEF_TRAIL(name) auto get_##name() -> int { return io::§(trailing_ret_fn)
#define IMPL_RESET() void Item::reset() { this->§(out_of_line_method)
#define IMPL_OP_ADD() int Item::operator+(int n) { return this->§(out_of_line_operator)
#define DEF_C_API(name) extern "C" int api_##name() { io::§(extern_c_fn_macro)
#define DEF_TEMPLATE_CLASS() template <class T> struct Generated { int gen_field; void m() { this->§(template_class_macro)
#define GUARD_CALL(cond, x) if(cond) OTHER_SCOPE(x) { io::§(stmt_guard_macro)

// Inactive `#if 0` branches stay silent (including `#param`), and unbalanced
// braces inside `#if 0` do not corrupt macros defined after `#endif`.
#if 0
enum UnfinishedEnum {
#define DEAD_MACRO(x) io::§(inactive_branch)
#define DEAD_STRINGIZE(arg) #ar§(inactive_stringize)
#endif
#define AFTER_DEAD_ENUM(val_after) #val_§(after_dead_enum)
