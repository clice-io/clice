// A variable stands for the expression only where the code needs nothing
// of it but its value: not past a call that may change what it reads, not
// where a constant is needed, not where only a temporary binds or moves,
// not when it would refer to a temporary the expression creates. A
// bit-field is copied where only read, and every occurrence is replaced
// only when nothing between them changes the value.

namespace std {

template <class T>
struct remove_reference {
    using type = T;
};

template <class T>
struct remove_reference<T&> {
    using type = T;
};

template <class T>
constexpr typename remove_reference<T>::type&& move(T&& value) noexcept {
    return static_cast<typename remove_reference<T>::type&&>(value);
}

}  // namespace std

int global;
int set();
int scale(int value);
int counter();
void use(int value);

int after_call() {
    global = 0;
    return (set(), §(after_call)⟦global + 1⟧);
}

struct Pinned {
    Pinned();
    Pinned(Pinned&&) = delete;
    Pinned(const Pinned&) = delete;
    ~Pinned();
};

Pinned make_pinned();
void take(Pinned pinned);

void pinned() {
    take(§(pinned)⟦make_pinned()⟧);
}

struct Empty {};

Empty make_empty();
int pick(const Empty& value);
int pick(Empty&& value);

int overloaded() {
    return pick(§(overloaded)⟦make_empty()⟧);
}

bool null_check(int* p) {
    return p == §(null)⟦0⟧;
}

char narrowed() {
    char c{§(narrowed)⟦100 + 1⟧};
    return c;
}

void constant() {
    use(§(constant_occurrence)⟦1 + 2⟧);
    constexpr int k = 1 + 2;
    use(k);
}

int repeated_call(int x) {
    int a = §(calls)⟦scale(x)⟧ * 2;
    int b = scale(x) + 1;
    return a + b;
}

struct Node {
    Node* link;
    int value;
};

int through_pointer(Node* node) {
    int a = (§(pointer)⟦node->value⟧ + 1) * 2;
    int b = node->value;
    return a + b;
}

struct Flags {
    unsigned ready : 1;
    unsigned count : 3;
};

int bits(Flags& flags) {
    int total = §(read_bits)⟦flags.count⟧ + 1;
    §(written_bits)⟦flags.ready⟧ = 1;
    return total;
}

int once() {
    static int first = §(static_init)⟦counter() + 1⟧;
    return first;
}

const int& larger(const int& a, const int& b);

int temporary_reference(int x) {
    return §(temporary_reference)⟦larger(x, 0)⟧ + 1;
}

struct Text {
    Text();
    ~Text();
    const char* data() const;
};

Text name();
Text join(const Text& text, const char* suffix);
int print(const char* text);
int length(const Text& text);

int temporary_pointer() {
    return print(§(temporary_pointer)⟦name().data()⟧);
}

int owned_temporary() {
    return length(§(owned_temporary)⟦join(name(), "!")⟧);
}

struct Wrapper {
    Text text;
};

Wrapper wrap();
void consume(Text text);

void field_of_temporary() {
    consume(§(field_of_temporary)⟦wrap()⟧.text);
}

int comma(int a, int b) {
    return (§(comma)⟦a + 1, b + 2⟧) * 3;
}

struct Stepper {
    int step(int by);
};

int bound_member(Stepper& stepper) {
    return §(bound_member)⟦stepper.step⟧(1);
}

struct Bit {
    unsigned on : 1;
};

bool promoted(Bit bit) {
    return §(promoted)⟦bit.on⟧ < -1;
}

template <int N>
struct Sized {};

void constant_initializer() {
    const int size = (§(constant_initializer)⟦1 + 2⟧) * 3;
    Sized<size> sized;
}

bool parenthesized_null(int* p) {
    return p == (§(parenthesized_null)⟦0⟧);
}

char narrowed_operand() {
    char c{100 + §(narrowed_operand)⟦1 * 2⟧};
    return c;
}

long widened(int x) {
    long wide{§(widened)⟦x + 1⟧};
    return wide;
}

int choose(int& value);
int choose(const int& value);

int bound_to_const(int a, int b) {
    return choose(§(bound_to_const)⟦a + b⟧);
}

struct Reading {
    int get();
    int get() const;
};

const Reading read_only();

int const_prvalue() {
    return §(const_prvalue)⟦read_only()⟧.get();
}

struct Copyable {
    Copyable();
    Copyable(const Copyable&);
    Copyable(Copyable&&) = delete;
};

Copyable make_copyable();
void keep(Copyable value);

void deleted_move() {
    keep(§(deleted_move)⟦make_copyable()⟧);
}

void sink(int&& value);

int moved_occurrence(int x, int y) {
    int a = (§(moved_occurrence)⟦x + y⟧) * 2;
    sink(x + y);
    return a;
}

struct Label {
    char text[6];
};

void array_element() {
    Label label = {§(array_element)⟦"hello"⟧};
}

int pick_bits(unsigned value);
int pick_bits(int value);

int unpromoted(Bit bit) {
    return pick_bits(§(unpromoted)⟦bit.on⟧);
}

int pick_const(const Reading&& reading);
int pick_const(Reading&& reading);

int moved_const() {
    return pick_const(§(moved_const)⟦read_only()⟧);
}

#define DECLARE int extracted = 7

int macro_declared(int x) {
    DECLARE;
    return §(macro_declared)⟦x + 1⟧ + extracted;
}

namespace N {
constexpr int k = 2;
}

int qualified(int x) {
    int a = (N::k + x) * 2;
    using N::k;
    return a + (§(qualified)⟦k + x⟧);
}

struct Port {
    volatile int bits;
};

int volatile_read() {
    Port port{1};
    return (§(volatile_read)⟦port.bits + 1⟧) * (port.bits + 1);
}

const int& fallback(const int& value = 7);

int default_temporary() {
    return §(default_temporary)⟦fallback()⟧ + 1;
}

void take_bits(unsigned value);

bool promoted_once(Bit bit) {
    take_bits(§(promoted_once)⟦bit.on⟧);
    return bit.on < -1;
}

struct Shown {
    int show() const&;
    int show() &;
};

Shown make_shown();

int const_ref_member() {
    return §(const_ref_member)⟦make_shown()⟧.show();
}

int state;
void set_state();
__attribute__((pure)) int read_state();

int pure_call() {
    return (set_state(), §(pure_call)⟦read_state() + 1⟧);
}
