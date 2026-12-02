// A template is used through its instantiations, an argument-dependent call
// only in them, and an explicit instantiation names it too.
template <typename T>
void §(called)twice(T) {}

template <typename T>
void §(instantiated)once(T) {}

template void once<int>(int);

template <typename T>
struct Holder {
    void §(member)reset() {}
};

namespace ns {

struct Tag {};

void §(adl)helper(Tag tag) {
    if(false) {
        helper(tag);
    }
}

}  // namespace ns

template <typename T>
void run(T value) {
    helper(value);
}

void use() {
    twice(1);
    Holder<int>().reset();
    run(ns::Tag{});
}
