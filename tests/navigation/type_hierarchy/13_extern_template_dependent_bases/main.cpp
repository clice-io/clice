#include "inner.h"

struct ConcreteBase {};

template <typename...>
struct Wrapper;

template <typename T>
struct §(wrapper)Wrapper<T> : T {
    struct Nested;
};

template <typename T>
struct Wrapper<T>::Nested : ConcreteBase {};

extern template struct Outer<Base>;
template struct Outer<Base>;

extern template struct Wrapper<§(base)Base>;
template struct Wrapper<Base>;

Derived<Base> derived_value;
