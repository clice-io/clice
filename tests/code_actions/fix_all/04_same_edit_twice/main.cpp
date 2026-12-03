// Both fixes add `#include <utility>`, which goes in once.

struct Movable {
    Movable();
    Movable(const Movable&);
    Movable(Movable&&);
};

struct First {
    Movable held;
    First(const Movable& §(first)value) : held(value) {}
};

struct Second {
    Movable held;
    Second(const Movable& value) : held(value) {}
};
