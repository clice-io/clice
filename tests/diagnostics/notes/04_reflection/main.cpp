#include <meta>
#include <tuple>
#include <typeinfo>
#include <variant>

struct Invoice { unsigned id; };

namespace defaults {
template<class T>
constexpr unsigned select(unsigned id, bool enabled = (^^T == ^^unsigned)) {
    return enabled ? id : 0;
}
template<class T>
constexpr unsigned select_id(unsigned id) {
    return select<T>(id);
}
static_assert(select_id<unsigned>(42) == 42);
unsigned filter(Invoice row) {
    return select_id<unsigned>(row.id);
}
struct Options {
    bool enabled = (^^Invoice::id == ^^Invoice::id);
};
unsigned filter_explicit(Invoice row) {
    return select<unsigned>(row.id, Options{true}.enabled);
}
unsigned filter_default(Invoice row) {
    return select<unsigned>(row.id, Options{}.enabled);
}

unsigned load_id();
constinit bool known = (^^Invoice::id == ^^Invoice::id);
unsigned initial = select<unsigned>(load_id(), std::meta::is_type(^^Invoice));
unsigned implicit = select<unsigned>(load_id());
template<class T> struct Cache {
    inline static thread_local unsigned id = (^^T == ^^Invoice) ? load_id() : 0;
};
unsigned current() { return Cache<Invoice>::id; }
}

consteval std::meta::info column_type(std::meta::info field) {
    return std::meta::type_of(field);
}

static_assert(column_type(^^Invoice::id) == ^^unsigned);
static_assert(column_type(^^Invoice) == ^^unsigned);
static_assert(std::meta::is_same_type(^^unsigned, ^^Invoice::id));

template<class T> requires std::is_unsigned_v<T>
struct Identifier {};
static_assert(std::meta::can_substitute(^^Identifier, {column_type(^^Invoice::id)}));
static_assert(!std::meta::can_substitute(^^Identifier, {^^Invoice}));
constexpr auto invalid_id = std::meta::substitute(^^Identifier, {^^Invoice});

template<class, unsigned> struct Ledger {};
constexpr auto count = std::meta::reflect_constant(4u);
static_assert(std::meta::can_substitute(^^Ledger, {^^Invoice, count}));
static_assert(!std::meta::can_substitute(^^Ledger, {^^Invoice, ^^unsigned}));
static_assert(std::meta::can_substitute(^^Ledger, {^^Invoice, ^^Invoice::id}));
using Reader = unsigned (*)(Invoice, unsigned);
static_assert(std::meta::is_invocable_type(^^Reader, {^^Invoice, count}));
static_assert(std::meta::is_invocable_r_type(^^unsigned, ^^Invoice::id, {^^Invoice, ^^unsigned}));
static_assert(std::meta::is_convertible_type(^^Invoice, ^^Invoice::id));
static_assert(std::meta::common_type({^^unsigned, ^^Invoice::id}) == ^^unsigned);
static_assert(std::meta::invoke_result(^^Reader, {^^Invoice}) == ^^unsigned);

using Charges = std::tuple<Invoice, unsigned>;
using Payment = std::variant<Invoice, unsigned>;
static_assert(std::meta::tuple_element(0, ^^const Charges) == (^^const Invoice));
static_assert(std::meta::variant_alternative(1, ^^Payment) == ^^unsigned);
constexpr auto bad_charge_index = std::meta::tuple_element(2, ^^Charges);
constexpr auto bad_payment_index = std::meta::variant_alternative(3, ^^Payment);
constexpr auto invalid_charge = std::meta::tuple_element(0, ^^Invoice::id);

struct Draft {
    mutable unsigned revision;
};

consteval auto freeze(Draft draft) {
    return std::meta::reflect_constant(draft);
}

struct Wire;
consteval {
    auto id = std::meta::data_member_spec(^^unsigned, {.name = "id"});
    std::meta::define_aggregate(^^Wire, {id, ^^Invoice::id});
}

consteval {
    auto id = std::meta::data_member_spec(^^unsigned, {.name = "id"});
    std::meta::define_aggregate(^^Wire, {id, id});
}

consteval {
    auto net = std::meta::data_member_spec(^^unsigned, {.name = "amount"});
    auto gross = std::meta::data_member_spec(^^long, {.name = u8"amount"});
    std::meta::define_aggregate(^^Wire, {net, gross});
}

consteval {
    std::meta::data_member_spec(^^unsigned, {.name = "flags", .alignment = 8, .bit_width = 3});
}
consteval {
    std::meta::data_member_spec(^^unsigned, {.name = "code", .bit_width = -1});
}
consteval {
    std::meta::data_member_spec(^^unsigned, {.name = "class"});
}
static_assert(std::meta::bit_size_of(std::meta::data_member_spec(^^unsigned, {.bit_width = 0})) == 0);
consteval {
    std::meta::data_member_spec(^^unsigned, {.name = "", .bit_width = 0});
}
consteval {
    std::meta::data_member_spec(^^unsigned, {.name = std::string_view("id\0suffix", 9)});
}
static_assert(!std::meta::is_complete_type(^^Wire));

consteval {
    auto draft = std::meta::data_member_spec(^^char, {.name = "§(discarded)currency"});
    std::meta::define_aggregate(^^Wire, {draft});
    if (std::meta::size_of(^^Wire) == 1)
        __builtin_unreachable();
}
static_assert(!std::meta::is_complete_type(^^Wire));

consteval unsigned read_id(const Invoice& invoice) {
    return std::meta::extract<Invoice&>(^^invoice).id;
}

static_assert(read_id(Invoice{42}) == 42);

struct Receipt : Invoice {
    unsigned status : 2;
};
constexpr auto status_field = std::meta::extract<unsigned Receipt::*>(^^Receipt::§(status)status);
constexpr auto inherited_id = std::meta::extract<unsigned Receipt::*>(^^Invoice::§(inherited_id)id);
constexpr auto invoice_id = std::meta::extract<unsigned Invoice::*>(^^Invoice::id);
static_assert(Receipt{{42}, 1}.*invoice_id == 42);

consteval auto saved_id() {
    constexpr unsigned local_id = 42;
    return ^^local_id;
}
constexpr auto expired_id = saved_id();
constexpr auto invalid_read = std::meta::extract<unsigned>(expired_id);
constexpr auto invalid_value = std::meta::constant_of(expired_id);

consteval auto saved_reference(const Invoice& row) { return ^^row; }
constexpr Invoice original{42};
constexpr auto invalid_object = std::meta::object_of(saved_reference(original));

consteval unsigned invoice_code(unsigned id) { return id + 1; }
constexpr auto callback = std::meta::constant_of(^^invoice_code);

struct Currency;
consteval {
    auto currency = std::meta::data_member_spec(^^Currency, {.name = "currency"});
    std::meta::define_aggregate(^^Wire, {currency});
}
static_assert(!std::meta::is_complete_type(^^Wire));

consteval {
    auto currency = std::meta::data_member_spec(^^Currency&, {.name = "currency"});
    std::meta::define_aggregate(^^Wire, {currency});
}
static_assert(std::meta::type_of(^^Wire::§(published)currency) == ^^Currency&);
static_assert(sizeof(Wire) == sizeof(Currency*));
consteval {
    std::meta::define_aggregate(^^Wire, {});
}

template<unsigned I, class... Rows>
void inspect_rows(Rows... rows) {
    (void)^^rows...[I];
    using Selected = [:^^Rows...[I]:];
    static_assert(__is_same(Selected, Rows...[I]));
    (void)^^__func__;
}

void settle(Invoice);
void settle(unsigned);
constexpr auto ambiguous = ^^settle;
constexpr auto missing = ^^missing_handler;

template<class T> requires requires(T value) { value.id; }
void post(T);
constexpr auto post_invoice = ^^post<Invoice>;
constexpr auto post_number = ^^post<unsigned>;

using InvoiceView = Invoice;
constexpr auto inspection = std::meta::access_context::current();
static_assert(inspection.via(^^InvoiceView).designating_class() == ^^Invoice);
static_assert(inspection.via(std::meta::dealias(^^InvoiceView)).designating_class() == ^^Invoice);

constexpr auto reader = [](Invoice row) { return row.id; };
static_assert(!std::meta::has_inaccessible_nonstatic_data_members(^^decltype(reader), inspection));
struct Pending;
static_assert(!std::meta::has_inaccessible_bases(^^Pending, inspection));

namespace reports {
struct Report {
    friend auto publish(Report);
};
auto publish(Report);
}
constexpr auto publisher = ^^reports::§(publisher)publish;
constexpr auto pending_signature = std::meta::type_of(publisher);
namespace reports {
auto publish(Report) { return 42; }
}
static_assert(std::meta::type_of(publisher) == ^^int(reports::Report));
static_assert(std::meta::members_of(^^reports, inspection).back() == publisher);

namespace totals {
constexpr auto [units] = Invoice{42};
}
static_assert(std::meta::members_of(^^totals, inspection).size() == 1);
constexpr auto storage = std::meta::members_of(^^totals, inspection).front();
static_assert(std::meta::is_variable(storage) && !std::meta::has_identifier(storage));
static_assert(&[:storage:].id == &totals::units);
constexpr auto invalid_storage_name = std::meta::identifier_of(storage);

template<class T>
struct Record {
    T value;
};
template<auto Layout>
constexpr auto make_record() {
    typename [:Layout:] result{42};
    return result;
}
static_assert(make_record<^^Record<int>>().value == 42);
auto invalid_record = make_record<^^Record>();

template<bool Local>
void identify_invoice(Invoice row) {
    constexpr auto target = Local ? ^^row : ^^original;
    [] {
        using Info = decltype(typeid(([:§(target)target:])));
        (void)typeid(([:target:]));
    }();
}
template void identify_invoice<false>(Invoice);
template void identify_invoice<true>(Invoice);

namespace Retail {
extern "C" unsigned quote(unsigned units, unsigned cost = 5);
extern "C" unsigned quote(unsigned units = 6, unsigned cost);
}
constexpr auto price = ^^Retail::quote;
namespace Wholesale {
extern "C" unsigned quote(unsigned quantity, unsigned rate = 7);
}
unsigned total() {
    unsigned discount(unsigned amount = 1);
    return [:price:]() + [:price:](3) - [:^^discount:]();
}

template<auto...> struct Callbacks {};
template<template<class> class...> struct Stages {};
constexpr auto callbacks = ^^Callbacks<nullptr, static_cast<Reader>(nullptr)>;
consteval bool restore_callbacks() {
    auto args = std::meta::template_arguments_of(callbacks);
    return std::meta::type_of(args[0]) == (^^decltype(nullptr)) &&
           std::meta::type_of(args[1]) == std::meta::dealias(^^Reader) &&
           std::meta::substitute(^^Callbacks, args) == callbacks &&
           !std::meta::can_substitute(^^Stages, args);
}
static_assert(restore_callbacks());
constexpr auto invalid_stages =
    std::meta::substitute(^^Stages, std::meta::template_arguments_of(callbacks));

consteval void compare_reader(std::meta::info target) {
    (void)(target == ^^Reader && ^^callbacks == target);
    (void)(target == (^^Reader) && ^^callbacks == target);
}

namespace layout {
extern unsigned count;
constexpr auto variable = ^^count;
constexpr auto object = std::meta::object_of(variable);
alignas(32) extern unsigned count;
static_assert(std::meta::alignment_of(variable) == 32);
static_assert(std::meta::alignment_of(object) == 32);
struct Header {
    unsigned &counter;
    unsigned flags : 3;
};
static_assert(std::meta::size_of(^^Header::counter) == sizeof(unsigned*));
static_assert(std::meta::bit_size_of(^^Header::flags) == 3);
constexpr auto flag_bytes = std::meta::size_of(^^Header::flags);
constexpr auto flag_alignment = std::meta::alignment_of(^^Header::flags);
constexpr auto &alias = count;
constexpr auto alias_bits = std::meta::bit_size_of(^^alias);
constexpr auto value_alignment = std::meta::alignment_of(std::meta::reflect_constant(42));
struct Abstract : virtual Invoice { virtual void print() = 0; };
constexpr auto base = std::meta::bases_of(^^Abstract, inspection).front();
constexpr auto displacement = std::meta::offset_of(base);
}

#define INVOICE_FIELD(Name) unsigned Name;
struct Summary {
    INVOICE_FIELD(
        count
    )
};
constexpr auto count_location = std::meta::source_location_of(^^Summary::count);
static_assert(count_location.line() == __LINE__ - 4 && count_location.column() == 9);
