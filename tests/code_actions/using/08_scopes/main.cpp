// A using-declaration in the namespace brings a name too; a macro's use
// counts; a using-declaration goes where its target is declared, with a
// qualifier that names the same there; a declarator's own `*` stays.
namespace detail {
struct Widget {};
}  // namespace detail

namespace api {
using detail::Widget;
}  // namespace api

§(reexported)using namespace api;

Widget made;

namespace inner {
int value = 1;
}  // namespace inner

#define GET value

int read() {
    §(macro)using namespace inner;
    return GET;
}

namespace first {
struct A {};
}  // namespace first

using first::A;

namespace second {
struct B {};
}  // namespace second

void place() {
    A a;
    second::§(after_target)B b;
    namespace local = second;
    local::§(local_alias)B c;
}

§(pointer)using Pointer = int*;

int* single = nullptr;
int* shared = nullptr, count = 1;

namespace ns {
struct Foo {};
}  // namespace ns

§(redeclared_using)using ns::Foo;

namespace nested {
using ns::Foo;
}  // namespace nested

ns::Foo foo;

struct Base {
    void f();
};

struct Derived : Base {
    §(member_using)using Base::f;

    void g() {
        Base::f();
    }
};

§(const_pointer)using Ints = int*;

void pointers() {
    int* const first = nullptr, second = 1;
    int** third = nullptr, fourth = 1;
}

namespace shapes {
struct Circle {};
}  // namespace shapes

§(both_declarators)using shapes::Circle;
§(alias_declarators)using Round = shapes::Circle;

shapes::Circle left, right;

namespace parts {
struct Gear {
    ~Gear();
};
}  // namespace parts

namespace workshop {
§(destructor)using namespace parts;

void scrap(Gear* gear) {
    gear->~Gear();
}
}  // namespace workshop

namespace defaults {
int size = 10;
}  // namespace defaults

namespace sizing {
§(later_function)using namespace defaults;

int amount = size;

int size(int);
}  // namespace sizing
