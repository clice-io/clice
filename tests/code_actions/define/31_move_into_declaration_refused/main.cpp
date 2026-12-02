// What the header's declarations would not compile with stays out of them:
// a body needing a class the header only declares, its own or a nested
// one, by name, by value or through what a member destroys; a function a
// friend declaration alone would declare; a parameter renamed that the
// declaration names again, or named as a default argument names a
// variable, or one the definition leaves unnamed that the declaration
// names as the body names a variable; an attribute only the definition
// writes; a name a macro the declaration sees would replace.

#include "widget.h"

namespace ns {
struct Impl {
    int value;
};

int Widget::§(sized)sized() const {
    return sizeof(Impl);
}

int §(befriended)befriended(Widget widget) {
    return widget.sized();
}

auto §(measure)measure(int y) -> decltype(y) {
    return y;
}

struct Outer::Inner {
    int value;
};

int Outer::§(inner_size)inner_size() const {
    return sizeof(Inner);
}

int Outer::§(inners_size)inners_size() const {
    return sizeof inners;
}

struct Pimpl::Impl {
    int value;
};

Pimpl::§(destroyed)~Pimpl() {}

struct Opaque {
    int value;
};

void §(take)take(Opaque opaque) {}

int §(pad)pad(int fallback, int n) {
    return fallback + n;
}

[[gnu::cold]] void §(started)started() {}

int §(bounded)bounded(int) {
    return limit;
}

int §(scaled_by)scaled_by() {
    return factor;
}
}
