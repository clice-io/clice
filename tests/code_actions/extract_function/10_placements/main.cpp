// A member not using the object is static; a void function returning on
// every path is called, then returned from where code follows; a raw
// string moves with its lines as written. The function goes before the
// `extern "C"` beginning the definition, and into the namespace a
// qualified definition names; a reference it returns designates the
// caller's variables, passed by reference, and a variable a `decltype`
// names is passed as declared. Code calling a private constructor becomes
// a member; a const object is returned const, a bit-field's value promoted.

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

namespace geo {
int area(int width, int height);
int report(int width, int height);
}  // namespace geo

int geo::report(int width, int height) {
    return §(qualified_definition)⟦area(width, height) + 1⟧;
}

const int& larger(const int& a, const int& b);
int keep(const int& value);

int bigger(int a, int b) {
    return keep(§(reference_result)⟦larger(a, b)⟧);
}

int g(int value);

void declared_type(int x) {
    §(declared_type)⟦using T = decltype(x);
    T y = 1;
    g(y);⟧
}

class Widget {
    int value;

    Widget(int value) : value(value) {}

public:
    static Widget create(int x);
};

Widget Widget::create(int x) {
    return §(private_constructor)⟦Widget(x + 1)⟧;
}

struct Reading {
    int get();
    int get() const;
};

const Reading read_only();

int const_result() {
    return §(const_result)⟦read_only()⟧.get();
}

struct Flags {
    unsigned count : 3;
};

bool promoted(Flags&& flags) {
    return §(promoted_bits)⟦static_cast<Flags&&>(flags).count⟧ < -1;
}

struct Cell {
    int x;
};

void bump(Cell& cell);

int binding_alias(Cell& cell) {
    auto& [x] = cell;
    return §(binding_alias)⟦(bump(cell), x)⟧;
}
