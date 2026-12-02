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

struct Sensor {};

void poll(volatile Sensor& sensor) {
    sensor.§(volatile)refresh();
}

struct Crate {
    template <class T>
    struct Box {};

    void pack() {
        Box<int> box;
        §(specialization)wrap(box);
    }
};

struct Port {};

void listen(volatile Port& port) {
    §(volatile_argument)attach(port);
}
