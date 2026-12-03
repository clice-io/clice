// A conditional inside the function holding the call leaves the place
// before the function as it is: the declaration goes there.
int run(int value) {
#ifdef TRACE
    value += 1;
#endif
    return §(call)compute(value);
}
