// The declaration goes where every type it spells is declared; a class's own
// `operator->` leads to another class than the one to extend; `extern "C"`
// stays on the function it heads; a declaration after the call is the one to
// move up.
struct Widget {};

struct Pointer {
    Widget* operator->();
};

struct Shape {
    void draw() {
        §(self)outline(*this);
    }
};

void use(Pointer pointer) {
    pointer->§(arrow)resize();
}

extern "C" void entry() {
    §(linkage)missing();
}

void caller() {
    §(defined_later)helper(1);
}

static void helper(int value) {}
