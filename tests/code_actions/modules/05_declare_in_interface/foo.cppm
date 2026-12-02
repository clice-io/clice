export module foo;

export struct Sized;

export namespace foo {
int existing();
}

namespace bar {
export int other();
}

export template <class T>
struct Box {
    Box self() const {
        return *this;
    }
};

export struct Gadget {};

export struct Sized {
    int value;
};
