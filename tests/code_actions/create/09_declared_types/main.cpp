// The declaration goes where every type it spells is declared; a class's own
// `operator->` leads to another class than the one to extend; `extern "C"`
// stays on the function it heads.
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
