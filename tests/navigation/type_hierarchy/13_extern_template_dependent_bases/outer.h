template <typename...>
struct Outer;

template <typename T>
struct Outer<T> {
    struct Inner;
};

template <typename T>
struct Derived;

struct Base {};
Derived<Base>* forward_ref;
