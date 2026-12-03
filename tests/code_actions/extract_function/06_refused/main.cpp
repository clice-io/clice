// The action is not offered where the code would leave the new function
// by a jump or be jumped into, return on some paths only, declare what
// the code after it needs or destroy sooner what it declares, depend on
// where it is written, name the function's own types, find names through
// its using-directive or namespace alias, use a template's parameters,
// put the class body's indentation into a raw string, return a local
// object it would no longer move from, keep a reference to its result
// variable or return what refers to a temporary.

namespace tools {
int helper(int value);
}

int g(int value);

void loop(int n) {
    for(int i = 0; i < n; i += 1) {
        §(breaks)⟦if(g(i) > 0) {
            break;
        }⟧
        §(continues)⟦if(g(i) < 0) {
            continue;
        }⟧
    }
}

int partial(int x) {
    §(some_paths)⟦if(x > 0) {
        return 1;
    }⟧
    return 0;
}

void used_after(int x) {
    §(declared)⟦int* pointer = &x;⟧
    g(*pointer);
}

void named(int x) {
    §(function_name)⟦g(sizeof(__func__) + x);⟧
}

template <class T>
int generic(T value) {
    return §(template)⟦g(value) + 1⟧;
}

void jumps(int x) {
    §(into_label)⟦g(x);
again:
    g(x);⟧
    if(x > 0) {
        goto again;
    }
}

void directed(int x) {
    using namespace tools;
    §(directive)⟦helper(x);⟧
}

void jump_into(int x) {
    if(x > 0) {
        goto again;
    }
    §(jumped_into)⟦g(x);
again:
    g(x);⟧
}

void aliased(int x) {
    namespace t = tools;
    §(alias)⟦t::helper(x);⟧
}

void local_type(int x) {
    struct Point {
        int x;
    };

    §(local_type)⟦Point p{x};
    g(p.x);⟧
}

struct Guard {
    Guard();
    ~Guard();
};

void guarded(int x) {
    §(guard)⟦Guard guard;⟧
    g(x);
}

struct Text {
    const char* f() {
        §(raw_in_class)⟦return R"(a
b)";⟧
    }
};

struct Owner {
    Owner();
    Owner(Owner&&);
    Owner(const Owner&) = delete;
};

Owner build(bool flag) {
    Owner owner;
    §(returns_local)⟦if(flag) {
        return owner;
    }
    return Owner();⟧
}

int constant_result(int x) {
    §(constant_result)⟦const int limit = 4;⟧
    switch(x) {
        case limit: return 1;
        default: return 0;
    }
}

int* kept;

int reference_escapes() {
    §(reference_escapes)⟦int n = 1;
    int& alias = n;
    kept = &alias;⟧
    return n + *kept;
}

namespace io {
int print(int value);
}

int using_used_after(int x) {
    §(using_used_after)⟦using io::print;
    print(x);⟧
    return print(x + 1);
}

int directive_used_after(int x) {
    §(directive_used_after)⟦using namespace tools;
    g(x);⟧
    return helper(x);
}

void trace(int line = __builtin_LINE());

void default_location() {
    §(default_location)⟦trace();⟧
}

struct Name {
    Name();
    ~Name();
    const char* data() const;
};

struct Holder {
    Name text;
};

Name name();
Holder hold();
int show(const char* text);
void consume(Name text);

int temporary_pointer() {
    return show(§(temporary_pointer)⟦name().data()⟧);
}

void temporary_member() {
    consume(§(temporary_member)⟦hold().text⟧);
}

struct Widget {
    void run();
    int total = 0;
};

struct Config {
    int depth;
};

void Widget::run() {
    Config config{3};
    §(declared_after_class)⟦total += config.depth;⟧
}

int local_macro(int x) {
#define TWICE(v) ((v) * 2)
    §(local_macro)⟦int doubled = g(TWICE(x));⟧
#undef TWICE
    return doubled;
}

struct Wrapped {
    Wrapped(Owner&& owner);
};

Wrapped converted(bool flag) {
    Owner owner;
    §(returns_converted)⟦if(flag) {
        return owner;
    }
    return Owner();⟧
}

class Secret;

struct Helper {
    int reveal(Secret& secret);
};

class Secret {
    int value = 42;
    friend int Helper::reveal(Secret& secret);
};

int Helper::reveal(Secret& secret) {
    return §(friend_function)⟦secret.value + 1⟧;
}

int* pointer;

int escaped_address() {
    §(escaped_address)⟦int x = 1;
    pointer = &x;⟧
    return *pointer;
}

void constant_capture() {
    constexpr int n = 1;
    §(constant_capture)⟦constexpr int m = n;
    g(m);⟧
}

void split_conditional(int x) {
#if 1
    §(split_conditional)⟦g(x);
#endif
    g(x + 1);⟧
}

int partial_result(bool flag) {
    §(partial_result)⟦int x;
    if(flag) {
        x = 1;
    }⟧
    if(!flag) {
        x = 2;
    }
    return x;
}

int returned_name(int x) {
    return §(returned_name)⟦x⟧;
}

int jumped_result() {
    §(jumped_result)⟦int x;
    goto ready;
    x = 1;
ready:
    x = 2;⟧
    return x;
}

void* stack_memory(unsigned long size) {
    void* p = §(stack_memory)⟦__builtin_alloca(size)⟧;
    return p;
}

int LIMIT = 5;

int moved_definition() {
    int before = LIMIT;
    §(moved_definition)⟦g(0);
#define LIMIT 42
    g(1);⟧
#undef LIMIT
    return before;
}

int static_in_lambda() {
    static int n = 3;
    return §(static_in_lambda)⟦[] { return n; }()⟧;
}
