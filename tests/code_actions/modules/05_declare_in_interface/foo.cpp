module foo;

namespace foo {
int existing() {
    return 0;
}

auto §(fresh)fresh(int x = 42) {
    return x;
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
