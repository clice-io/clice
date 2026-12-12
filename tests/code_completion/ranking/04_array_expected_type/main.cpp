// Array and initializer_list braced initializers rank elements by the element
// type rather than the array or container type.
namespace std {
template <typename T>
class initializer_list {
    const T* first;
    unsigned long len;

public:
    constexpr initializer_list() noexcept : first(nullptr), len(0) {}
};
}  // namespace std

template <typename T>
struct Vec {
    Vec(std::initializer_list<T>);
};

enum Color { red, greenish };

int green_level = 0;
double green_ratio = 0.5;

void paint() {
    Color array_elem[] = { gr§(array_element) };
    Vec<Color> list_elem = { gr§(init_list_element) };
}
