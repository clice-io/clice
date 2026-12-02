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

template <typename T>
struct Box {};

template <typename T>
T identity(T value) {
    return value;
}

struct Holder {};

struct Later {};

void deduce(Holder holder) {
    holder.§(deduced)put(identity(Box<Later>{}));
}

struct T {};

template <typename T>
struct Store {
    T value;
};

void stock(Store<int>& store, T item) {
    store.§(template_member)add(item);
}

struct Name {};

void shadow(Name name) {
    int Name = 1;
    §(shadowed_type)label(Name, name);
}

int folded() {
    constexpr int size = §(constant)measure();
    return size;
}

void handle(int);
void handle(double);

void dispatch() {
    §(overload_set)route(handle);
}

struct Inline {}; void one_line(Inline value) { §(same_line)stamp(value); }

void caller() {
    §(defined_later)helper(1);
}

static void helper(int value) {}
