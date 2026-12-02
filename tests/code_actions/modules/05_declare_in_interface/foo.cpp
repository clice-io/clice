module foo;

namespace aux {}
namespace alias = aux;

namespace foo {
int §(existing)existing() {
    return 0;
}

auto §(fresh)fresh(int x = 42) {
    return x;
}
}

namespace bar {
int other() {
    return 1;
}

int §(gadget)uses_gadget(Gadget) {
    return 4;
}

int §(sized)sized(int n = sizeof(Sized)) {
    return n;
}

int §(in_bar)in_bar() {
    return 2;
}
}

namespace baz {
int §(in_baz)in_baz() {
    return 3;
}
}

int §(global)global() {
    return 1;
}

static int §(internal)internal() {
    return 2;
}

struct Local {};

int §(uses_local)uses_local(Local) {
    return internal();
}

auto §(hidden)hidden() {
    return Local{};
}

[[noreturn]] void §(fails)fails() {
    __builtin_trap();
}

auto §(boxed)boxed() {
    return Box<Local>{}.self();
}

auto §(twice)twice() {
    return 2;
}

auto twice();
