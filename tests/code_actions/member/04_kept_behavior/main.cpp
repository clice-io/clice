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

struct Unmovable {
    Unmovable(const Unmovable&) = default;
    Unmovable(Unmovable&&) = delete;
    Unmovable& operator=(const Unmovable&) = default;
};

struct Kept {
    Kept(Unmovable §(copied_instead)value) {}
};

struct Sized {
    Sized(const int (&§(array)values)[2]) {}
};

struct Guarded {
    Guarded(const Guarded&) = default;

protected:
    Guarded() = default;
};

struct Holding {
    Holding(const Guarded& §(protected_default)guarded) {}

    Holding() {}
};

struct Hidden {
    Hidden(const Hidden&) = default;

private:
    ~Hidden() = default;
};

struct Destroyed {
    Destroyed(const Hidden& §(private_destructor)hidden) {}
};

struct Locked {
    Locked(const Locked&) = default;

private:
    Locked& operator=(const Locked&) = default;
};

struct Assigning {
    Assigning(const Locked& §(private_assignment)locked) {}
};
