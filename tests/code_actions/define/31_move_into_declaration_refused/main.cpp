// What the header's declarations would not compile with stays out of them:
// a body needing a class the header only declares, its own or a nested
// one, by name or an alias, by value, by stepping a pointer, casting or
// catching, or through what a member or a base destroys; a function a
// friend declaration alone would declare; a parameter renamed that the
// declaration names again, or named as a default argument names a
// variable, directly or through a macro, or one the definition leaves
// unnamed that the declaration names as the body, or a macro it expands,
// names a variable; a call taking a default argument only a later
// declaration gives; a class the body defines, packed otherwise in the
// class; an attribute or a default template argument only the definition
// writes; a name a macro the declaration sees would replace, in the body or
// in a macro it expands, or one found through a using-directive the header
// writes after it.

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

struct Packed::Impl {
    int value;
};

Packed::§(packed)~Packed() {}

struct Detail {
    int value;
};

Based::§(based)~Based() {}

struct Node {
    int value;
};

Node* §(next)next(Node* node) {
    return node + 1;
}

struct Opaque {
    int value;
};

void §(take)take(Opaque opaque) {}

void §(catches)catches() {
    try {
    } catch(OpaqueAlias&) {
    }
}

struct Source {
    virtual ~Source() {}
};

Interface* §(cast_source)cast_source(Source* source) {
    return dynamic_cast<Interface*>(source);
}

template <class T = int>
int §(defaulted)defaulted() {
    return sizeof(T);
}

int §(read_count)read_count(int) {
    return READ_COUNTER;
}

int §(aliased)aliased() {
    return ALIASED;
}

int §(widened)widened(int width, int extra) {
    return width + extra;
}

int defaulting(int n = 42);

int §(calls_default)calls_default() {
    return defaulting();
}

int Packet::§(meta_size)meta_size() {
    struct Meta {
        char c;
        int i;
    };

    return sizeof(Meta);
}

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

int ns::§(with_bonus)with_bonus() {
    return bonus;
}
