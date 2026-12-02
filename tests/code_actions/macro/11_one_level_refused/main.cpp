// One level is not offered where the text would expand otherwise than
// the invocation did: an argument the preprocessor expanded first reaching
// a nested macro as written or put in twice, a macro naming itself, or a
// __LINE__, a nested macro's too, moved to another line. A macro naming
// itself is not expanded fully either: its name left in the expansion
// would expand again.

#define STR_(x) #x
#define STR(x) STR_(x)
#define VALUE 42
#define PAIR 1, 2
#define ADD(a, b) a + b
#define APPLY(x) ADD(x)
#define TWICE(x) ((x) + (x))
#define LINE_OF(x) TWICE(__LINE__)
#define AT(x) LINE_OF(x)

int twice(int x);
#define twice(x) (twice(x) + twice(x))

void f(int a) {
    const char* s = §(stringized)STR(VALUE);
    int sum = §(split)APPLY(PAIR);
    int line = §(lines)LINE_OF(
        0);
    int doubled = §(self)twice(a);
    int counted = §(counter)TWICE(__COUNTER__);
    int nested_line = §(nested_lines)AT(
        0);
}
