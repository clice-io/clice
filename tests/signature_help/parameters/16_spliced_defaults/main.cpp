namespace Retail {
extern "C" unsigned quote(unsigned units, unsigned cost = 5);
extern "C" unsigned quote(unsigned units = 6, unsigned cost);
}
constexpr auto price = ^^Retail::quote;
namespace Wholesale {
extern "C" unsigned quote(unsigned quantity, unsigned rate = 7);
}

unsigned tax(unsigned amount = 42);
static_assert(__builtin_meta_has_default_argument(__builtin_meta_parameter_at(^^tax, 0)));
unsigned total() {
    unsigned tax(unsigned subtotal);
    return [:price:](§(retail)) + [:^^tax:](§(global));
}
