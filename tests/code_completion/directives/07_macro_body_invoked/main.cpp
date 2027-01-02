namespace api {

struct Widget {
    int width;
    void render();
};

int helper();

}  // namespace api

// Invoked with a concrete Widget argument: native expansion deduces `x` as Widget.
#define USE_WIDGET(x) x.§(invoked_member)

// Invoked with a Widget pointer: `.` -> `->` fix-it maps back to the macro body.
#define USE_WIDGET_PTR(p) p.§(invoked_dot_to_arrow)

// Invoked function-like macro still offers its own parameter name on unqualified prefix.
#define USE_PARAM_NAME(my_param) my_p§(invoked_param_name)

// Invoked inside a class definition (non-function macro context).
#define DECL_FIELD() api::§(invoked_in_class)

// Invoked inside a function referencing caller's local variable.
#define READ_CALLER_LOCAL() caller_widget.§(invoked_caller_local)

// Invoked with wrong argument count while editing: falls back to synthetic body.
#define MISMATCHED_ARGS(a, b) api::§(mismatched_fallback)

struct Panel {
    DECL_FIELD()
};

void drive_member(api::Widget value) {
    USE_WIDGET(value);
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
}

void drive_mismatch() {
    MISMATCHED_ARGS(1);
}
