// One level puts the arguments in as written, performs the body's
// stringizing and pasting, and resolves its variadic forms; where nothing
// nested is left, it is the full expansion and offered only as that. An
// object-like macro naming a function-like one leaves the arguments after
// it to that one.

#define TWICE(x) ((x) + (x))
#define WRAP(x) TWICE(x)
#define EMIT(...) log_line(__VA_ARGS__)
#define LOG(format, ...) EMIT(format __VA_OPT__(, ) __VA_ARGS__)
#define GNU_LOG(format, ...) EMIT(format, ##__VA_ARGS__)
#define SHOW(x) EMIT(#x, x)
#define CALL_GETTER(name) TWICE(get_##name())
#define CAT(a, b) a##b
#define NAME CAT(foo, bar)
#define STR(x) #x
#define LIST(...) #__VA_ARGS__
#define COMMA(x, ...) LIST(x, ##__VA_ARGS__)
#define ZERO(...) LIST(0, ##__VA_ARGS__)

int foobar = 1;
int get_size();
void log_line(const char* format, ...);

void f(int a) {
    §(wrap)WRAP(a + 1);
    §(log)LOG("%d", a);
    §(empty_log)LOG("plain");
    §(gnu_log)GNU_LOG("plain");
    §(show)SHOW(a + 1);
    §(getter)CALL_GETTER(size);
    int n = §(object)NAME;
    const char* s = §(stringized)STR(TWICE(a));
    const char* e = §(empty_variadic)COMMA(1,);
    const char* z = §(variadic_only)ZERO();
}

#define ID(x) x
#define ALIAS ID

int g() {
    §(gnu_args)GNU_LOG("%d", 1);
    §(quoted)SHOW("quoted");
    return §(alias)ALIAS(1);
}
