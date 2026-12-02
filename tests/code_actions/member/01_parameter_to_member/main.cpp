namespace std {

template <class T>
T&& move(T& value) {
    return static_cast<T&&>(value);
}

}  // namespace std

struct Name {
    Name() = default;
    Name(const Name&) = default;
    Name(Name&&) = default;
    Name& operator=(const Name&) = default;
    Name& operator=(Name&&) = default;
};

class Widget {
public:
    Widget(Name §(moved)name, const Name& §(copied)label, int §(scalar)size) {}

private:
    int id = 0;
};
