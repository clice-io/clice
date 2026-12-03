// A using-declaration in the namespace brings a name too; a macro's use
// counts; a using-declaration goes where its target is declared; a
// destructor's name stays as it is.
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
