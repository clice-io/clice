// Explicit instantiation definition after extern template of a partial
// specialization, and member field hover on a forward-declared class template.

template <typename...>
struct Outer;

/// Partial specialization of Outer.
template <typename T>
struct Outer<T> {
    struct Inner;
};

template <typename T>
struct Outer<T>::Inner {
    int value = 1;
};

extern template struct §(extern_partial)Outer<int>;
template struct §(def_partial)Outer<int>;

template <typename T>
struct Box;

Box<int>* forward_box;

template <typename T>
struct Box {
    int count = 42;
};

int use(Outer<int>::Inner inner, Box<int> box) {
    return inner.§(inner_field)value + box.§(box_field)count;
}
