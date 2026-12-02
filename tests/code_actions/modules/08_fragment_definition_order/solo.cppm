// A definition taking a class by value goes past where the private module
// fragment defines it: at the end of the file rather than in the block of
// its namespace before it.

export module solo;

namespace solo {
export struct Opaque;
export void §(take)take(Opaque opaque);
}

module :private;

namespace solo {
void unused() {}
}

struct solo::Opaque {};
