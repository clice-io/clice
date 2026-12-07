// Creating a missing member on an instantiation whose class template or member
// class was forward-declared before its definition inserts into the definition.

template <typename T>
struct Box;

Box<int>* forward_box;

template <typename T>
struct Box {
public:
    int value = 0;
};

template <typename T>
struct Outer {
    struct Inner;
};

template <typename T>
struct Outer<T>::Inner {
public:
    int value = 0;
};

void use(Box<int>& box, Outer<int>::Inner& inner) {
    box.§(box_method)reset(1);
    inner.§(inner_method)clear();
}
