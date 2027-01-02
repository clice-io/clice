namespace api {

struct Widget {
    int width;
    void render();
};

struct Point {
    int x;
    int y;
    int z;
};

template <typename T>
struct Box {
    T value;
    int size() const;
};

template <int N>
struct Storage {
    int capacity() const;
};

int helper();

}  // namespace api

// Indirect invocation through an earlier wrapper macro still uses Tier 1.
#define WRAP_WIDGET(s) READ_INDIRECT(s)
#define READ_INDIRECT(x) x.w§(indirect_invoked)

// Invoked with a concrete Widget argument: native expansion deduces `x` as Widget.
#define USE_WIDGET(x) x.§(invoked_member)

// Inactive `#undef` inside `#if 0` does not block native expansion below.
#define USE_AFTER_DEAD_UNDEF(x) x.r§(after_dead_undef)
#if 0
#undef USE_AFTER_DEAD_UNDEF
#endif

// Invoked with a Widget pointer: `.` -> `->` fix-it maps back to the macro body.
#define USE_WIDGET_PTR(p) p.§(invoked_dot_to_arrow)

// Invoked function-like macro still offers its own parameter name on unqualified prefix.
#define USE_PARAM_NAME(my_param) my_p§(invoked_param_name)

// Invoked inside a class definition (non-function macro context).
#define DECL_FIELD() api::§(invoked_in_class)

// Invoked inside a function referencing caller's local variable.
#define READ_CALLER_LOCAL() caller_widget.§(invoked_caller_local)

// Invoked designated-initializer macro filters literal already-written fields
// without filtering unexpanded macro parameter names.
#define MAKE_PT(a) api::Point{ .x = a, .§(invoked_designator) }
#define MAKE_PT_PARAM(z) api::Point{ .z = 0, .§(invoked_param_designator)y = 1 }

// Invoked constructor initializer macro with braced initializer does not crash,
// while a macro ending with a constructor body still inserts initializer parens.
#define INIT_CTOR fi§(invoked_ctor_init)eld{0}
#define CTOR_WITH_BODY() InitHost(int) : fi§(invoked_ctor_body) { if(true) { (void)0; } }

// Invoked template macros resolve both type and non-type template arguments.
#define MAKE_BOX(T)                                                                                \
    api::Box<T> boxed{};                                                                           \
    boxed.§(invoked_type_param)

#define USE_STORAGE(N)                                                                             \
    api::Storage<N> store{};                                                                       \
    store.§(invoked_nontype_param)

// Invoked with wrong argument count while editing: falls back to synthetic body.
#define MISMATCHED_ARGS(a, b) api::§(mismatched_fallback)

struct Panel {
    DECL_FIELD()
};

struct InitHost {
    int field;
    InitHost() : INIT_CTOR {}
    CTOR_WITH_BODY()
};

void drive_member(api::Widget value) {
    WRAP_WIDGET(value);
    USE_WIDGET(value);
    USE_AFTER_DEAD_UNDEF(value);
}

void drive_ptr(api::Widget* ptr) {
    USE_WIDGET_PTR(ptr);
}

void drive_param(api::Widget value) {
    USE_PARAM_NAME(value);
}

void drive_local() {
    api::Widget caller_widget{};
    READ_CALLER_LOCAL();
    auto pt = MAKE_PT(1);
    (void)pt;
    auto pt2 = MAKE_PT_PARAM(x);
    (void)pt2;
}

void drive_box() {
    MAKE_BOX(int)
}

void drive_storage() {
    USE_STORAGE(4)
}

void drive_mismatch() {
    MISMATCHED_ARGS(1);
}
