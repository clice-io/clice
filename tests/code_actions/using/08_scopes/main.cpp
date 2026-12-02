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
