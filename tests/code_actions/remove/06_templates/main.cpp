// A template is used through its instantiations.
template <typename T>
void §(called)twice(T) {}

template <typename T>
struct Holder {
    void §(member)reset() {}
};

void use() {
    twice(1);
    Holder<int>().reset();
}
