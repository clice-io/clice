// A list already designated gets the members it leaves out, each in its
// place in the declaration order.
struct Options {
    int width;
    int height;
    int depth;
};

Options make() {
    return §(designated){.height = 480};
}
