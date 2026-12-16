template<unsigned N>
struct Frame {
    unsigned char data[N];
};

template<class T>
constexpr unsigned width = sizeof(T);

using Header = Frame<§(width)template [:^^width:]<unsigned>>;
static_assert(sizeof(Header) == sizeof(unsigned));
