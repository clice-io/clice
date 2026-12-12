#include <meta>

struct Invoice {
    unsigned customer_id;
    unsigned invoice_id;
};

consteval std::meta::info select_key(bool customer) {
    if (customer) return ^^Invoice::customer_id;
    return ^^Invoice::§(field)invoice_id;
}

constexpr auto key = select_key(false);
static_assert(std::meta::parent_of(key) == ^^Invoice);
using Key = [:std::meta::type_of(key):];

constexpr Key read(Invoice invoice) {
    return invoice.§(splice)[:§(operand)key:];
}

static_assert(read({7, 42}) == 42);
