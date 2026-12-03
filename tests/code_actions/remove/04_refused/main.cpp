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
