// A member not using the object is static; a void function returning on
// every path is called, then returned from where code follows; a raw
// string moves with its lines as written. The function goes before the
// `extern "C"` beginning the definition, and the comment above it.

void report(int value);

class Math {
public:
    int square(int x) const {
        return §(static_member)⟦x * x⟧;
    }
};

void early(int x) {
    §(void_tail)⟦if(x > 0) {
        report(x);
        return;
    }
    report(-x);
    return;⟧
}

void middle(int x) {
    if(x) {
        §(void_middle)⟦report(x);
        return;⟧
    }
    report(0);
}

const char* text() {
    §(raw_free)⟦return R"(a
b)";⟧
}

struct Point {
    int x;
};

Point braced(int a) {
    §(braced_return)⟦return {a};⟧
}

extern "C" int linked(int x) {
    return §(unbraced_linkage)⟦x + 1⟧;
}

// Adds one.
extern "C" int documented(int x) {
    return §(documented_linkage)⟦x + 1⟧;
}
