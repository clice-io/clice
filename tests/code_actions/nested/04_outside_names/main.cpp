// Moving out needs what the text names outside the function too: `this`, a
// local behind a macro. A statement holding the definition, or a qualifier
// only a member takes, keeps it in place.
#define VALUE local

struct Counter {
    int count = 0;
    void tick();
    void operator()();
};

void Counter::tick() {
    int §(self)current() { return this->count; }
}

void Counter::operator()() {
    void §(operator)inner() {}
}

int outer() {
    int local = 1;
    int §(macro)read() { return VALUE; }
    if(local) void §(statement)skip() {}
    int §(qualified)get() const { return 1; }
    return local;
}

#define AGAIN again()

int recursive() {
    int §(macro_recursion)again() { return AGAIN; }
    return again();
}

void declared() {
    void twice();
    void §(redeclared)twice() {}
    twice();
}

namespace tools {
struct Wrench {};
}  // namespace tools

void workshop() {
    using namespace tools;
    int §(local_directive)turn(Wrench wrench) { return 0; }
}

void consume(int (*)());

void callbacks() {
    int §(callback)answer() { return 42; }
    consume(answer);
}

int scaled() {
#define SCALE 3
    int base = 1;
    int §(macro_inside)triple(int value) { return value * SCALE; }
    return triple(base);
}
