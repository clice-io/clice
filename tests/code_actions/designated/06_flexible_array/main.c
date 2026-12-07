// A flexible array member takes no initializer.
struct Buffer {
    int size;
    int data[];
};

int use(void) {
    struct Buffer buffer = §(flexible){1};
    return buffer.size;
}
