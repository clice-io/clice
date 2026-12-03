// A conditional inside the function holding the call leaves the place
// before the function as it is: the declaration goes there. One splitting
// the function's head leaves no place every configuration compiles.
int run(int value) {
#ifdef TRACE
    value += 1;
#endif
    return §(call)compute(value);
}

#ifdef WIDE
long scaled(long value) {
#else
int scaled(int value) {
#endif
    return §(split_head)scale(value);
}
