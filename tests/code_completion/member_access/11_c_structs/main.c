// A C struct completes its fields, and nothing a C++ class has implicitly;
// a member access on a call clang could not make sense of, nothing.
struct point {
    int x;
    int y;
};

int sum(struct point p) {
    return p.§(member);
}

struct point at(int);

int broken(void) {
    return (int)(at(1, 2)).§(broken_call);
}
