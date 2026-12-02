// The member must construct as the parameter passes it, and leave the
// class's other constructors and its assignment working.
struct Pinned {
    Pinned();
    Pinned(const Pinned&) = delete;
};

struct Shape {
    virtual ~Shape() = default;
    virtual int area() const = 0;
};

struct Fixed {
    const int value = 0;
};

struct Tag {};

struct Copied {
    Copied(const Pinned& §(deleted)pinned) {}
};

struct Abstract {
    Abstract(const Shape& §(abstract)shape) {}
};

struct Assigned {
    Assigned(const Fixed& §(unassignable)fixed) {}
};

struct Counted {
    Counted(int& §(reference)count) {}

    Counted() {}
};

struct Tagged {
    Tagged(const Tag& §(other)tag) {}

    Tagged() {}
};
