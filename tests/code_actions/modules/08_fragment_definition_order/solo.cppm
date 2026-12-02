// A definition taking a class by value, or destroying a member needing
// one complete, goes past where the private module fragment defines it: at
// the end of the file rather than in the block of its namespace before it.

export module solo;

namespace solo {
export struct Opaque;
export void §(take)take(Opaque opaque);

template <class T>
struct Holder {
    ~Holder() {
        static_assert(sizeof(T) > 0);
    }
};

export struct Shell {
    struct Core;
    §(shell)~Shell();
    Holder<Core> core;
};
}

module :private;

namespace solo {
void unused() {}
}

struct solo::Opaque {};

struct solo::Shell::Core {};
