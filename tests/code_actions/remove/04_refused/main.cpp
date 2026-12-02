// What runs without its name being written is never removed: constructors,
// destructors, operators, virtual functions, deleted functions, main.
struct Shape {
    §(constructor)Shape() {}
    ~§(destructor)Shape() {}
    virtual int §(virtual)area() const { return 0; }
    bool operator§(operator)==(const Shape&) const { return true; }
};

void §(deleted)take(long) = delete;

int §(entry)main() {
    return 0;
}

template <class T>
void §(specialized)reset(T) {}

template <>
void reset<int>(int) {}

struct Holder {
    friend void §(friend)visit(Holder);
};

void visit(Holder) {}

[[gnu::used]] static void §(used_attribute)keep() {}

__attribute__((weak)) void §(weak)fallback() {}
