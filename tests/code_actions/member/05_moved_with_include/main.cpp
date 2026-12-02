// Moving the parameter into the member includes <utility> for std::move
// where the file has no declaration of it.
struct Name {
    Name() = default;
    Name(const Name&) = default;
    Name(Name&&) = default;
    Name& operator=(const Name&) = default;
    Name& operator=(Name&&) = default;
};

class Widget {
public:
    Widget(Name §(moved)name) {}
};
