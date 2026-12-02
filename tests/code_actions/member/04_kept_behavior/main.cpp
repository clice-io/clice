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

struct Copyable {
    Copyable(const Copyable& §(own_type)other) {}
};

struct MoveOnly {
    MoveOnly() = default;
    MoveOnly(const MoveOnly&) = delete;
    MoveOnly(MoveOnly&&) = default;
    MoveOnly& operator=(const MoveOnly&) = delete;
    MoveOnly& operator=(MoveOnly&&) = default;
};

struct Owner {
    Owner(const MoveOnly §(const_value)owned) {}
    Owner(const Owner&) = delete;
    Owner& operator=(const Owner&) = delete;
};

struct Generic {
    Generic(int& §(template_constructor)count) {}

    template <class T>
    Generic(T) {}
};

struct Assignable {
    Assignable(int& §(defaulted_assignment)count) {}

    Assignable& operator=(const Assignable&) = default;
};

struct Register {
    Register(const Register&) = default;
};

struct Device {
    Device(const volatile Register& §(volatile_copy)port) {}
};

struct Unique {
    Unique() = default;
    Unique(const Unique&) = delete;
};

template <class T>
struct Wrapper {
    Wrapper(const T& §(instantiated)value) {}
};

void wrap(const Unique& unique) {
    Wrapper<Unique> wrapped(unique);
}

struct Counter {
    Counter(int start);
};

using Count = int;

Counter::Counter(Count §(later_alias)start) {}

template <class... Bases>
struct Mixin : Bases... {
    Mixin(int §(after_pack)id) : Bases()... {}
};

template <class T>
struct Slot {
    Slot(T §(lvalue_argument)value) {}
};

void fill(int& target) {
    Slot<int&> slot(target);
}
