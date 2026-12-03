// A class value the statement consumed as a temporary is moved from the
// variable, a move-only one included; bound to a reference to const or
// used for a member, the variable itself serves.

namespace std {

template <class T>
struct remove_reference {
    using type = T;
};

template <class T>
struct remove_reference<T&> {
    using type = T;
};

template <class T>
constexpr typename remove_reference<T>::type&& move(T&& value) noexcept {
    return static_cast<typename remove_reference<T>::type&&>(value);
}

}  // namespace std

struct Buffer {
    Buffer(int size);
    Buffer(Buffer&&);
    Buffer(const Buffer&) = delete;
    ~Buffer();
    int size() const;
};

Buffer make(int size);
void consume(Buffer buffer);
void inspect(const Buffer& buffer);

void f(int n) {
    consume(§(moved)⟦make(n)⟧);
    inspect(§(bound)⟦make(n)⟧);
    int size = §(member)⟦make(n)⟧.size();
}
