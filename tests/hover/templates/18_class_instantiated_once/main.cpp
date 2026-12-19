// Inside a class template the unit instantiates once, a dependent name means
// what it means in that instantiation; with several, it stays as written.

struct Narrow {
    using unit = char;
};

struct Wide {
    using unit = char8_t;
};

template <typename T>
struct Text;

template <>
struct Text<char> {
    using view = Narrow;
};

template <>
struct Text<char8_t> {
    using view = Wide;
};

template <typename T>
struct Once {
    using Unit = typename Text<T>::§(once)view::unit;

    void put() {
        typename Text<T>::§(once_body)view chosen{};
    }
};

template <typename T>
struct Twice {
    using Unit = typename Text<T>::§(twice)view::unit;
};

template struct Once<char>;
template struct Twice<char>;
template struct Twice<char8_t>;
