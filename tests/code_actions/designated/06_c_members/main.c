// A member designated twice keeps the last value; a flexible array member
// takes no initializer.
struct Pair {
    int a;
    int b;
    int c;
};

struct Buffer {
    int size;
    int data[];
};

int use(void) {
    struct Pair twice = §(repeated){.a = 1, .a = 2, .c = 3};
    struct Buffer buffer = §(flexible){1};
    return twice.c + buffer.size;
}
