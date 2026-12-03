// Moving out needs what the text names outside the function too, `this`
// among them; a macro is no name of the function's.
#define SCALE 3

struct Counter {
    int count = 0;
    void tick();
};

void Counter::tick() {
    int §(self)current() { return this->count; }
}

void consume(int (*)());

void callbacks() {
    int §(callback)answer() { return 42; }
    consume(answer);
}

int scaled() {
    int base = 1;
    int §(macro_inside)triple(int value) { return value * SCALE; }
    return triple(base);
}
