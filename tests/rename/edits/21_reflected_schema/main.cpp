#include <type_traits>

using Descriptor = decltype(^^int);
struct Column {
    Descriptor type;
};
static_assert(std::is_reflection<const Descriptor>::value);
static_assert(!std::is_reflection_v<Column> && !std::is_reflection_v<Descriptor&>);
static_assert(std::is_consteval_only_v<Column[]> && std::is_consteval_only<Descriptor*>::value);
static_assert(std::is_fundamental_v<Descriptor> && std::is_scalar_v<Descriptor>);
static_assert(!std::is_arithmetic_v<Descriptor> && !std::is_compound_v<Descriptor>);

#include <meta>
#include <tuple>
#include <variant>

struct Charge {
    unsigned cents;
};
struct Refund {
    unsigned credit;
};
enum class Code : unsigned short { charge, refund };
using Payload = std::variant<Charge, Refund>;
using Message = std::tuple<Code, Payload>;

struct Decode {
    constexpr Charge operator()(unsigned short, const Payload&) const & noexcept;
};

namespace meta = std::meta;
using Signature = Charge(unsigned short, const Payload&) const & noexcept;
constexpr auto signature = meta::type_of(^^Decode::§(call)operator());
static_assert(signature == ^^§(return_type)Charge(unsigned short, const Payload&) const & noexcept);
static_assert(signature == meta::dealias(^^§(signature_alias)Signature));
static_assert(!meta::is_noexcept(^^Signature) && meta::is_noexcept(signature));
static_assert(meta::is_const(^^Signature) && meta::is_lvalue_reference_qualified(signature));
static_assert(meta::tuple_size(^^Message) == 2);
constexpr auto code = meta::underlying_type(meta::tuple_element(0, ^^Message));
constexpr auto payload = meta::tuple_element(1, ^^Message);
static_assert(meta::variant_size(payload) == 2);
static_assert(!std::is_consteval_only_v<Message> && !meta::is_consteval_only_type(payload));
constexpr auto refund = meta::variant_alternative(1, payload);
constexpr meta::info args[] = {code, meta::add_lvalue_reference(meta::add_const(payload))};
struct Arguments {
    const meta::info* begin;
    const meta::info* end;
};
consteval auto begin(Arguments view) { return view.begin; }
consteval auto end(Arguments view) { return view.end; }
constexpr Arguments parameters{args, args + 2};
static_assert(meta::reflection_range<Arguments>);
static_assert(meta::can_substitute(^^std::tuple, parameters));
static_assert(meta::substitute(^^std::tuple, parameters) == ^^std::tuple<unsigned short, const Payload&>);
static_assert(meta::is_nothrow_invocable_type(^^Decode, parameters));
static_assert(meta::is_nothrow_invocable_type(^^Decode, args));
consteval bool decode_signature() {
    unsigned visits = 0;
    auto types = args | std::views::transform([&](meta::info type) {
        ++visits;
        return type;
    });
    return meta::is_invocable_r_type(^^Charge, ^^Decode, types) && visits == 2;
}
static_assert(decode_signature());
constexpr auto result = meta::invoke_result(^^Decode, args);
static_assert(result == meta::variant_alternative(0, payload));
static_assert(meta::common_reference({result, ^^Charge}) == ^^Charge);
static_assert(meta::common_type({code, ^^unsigned}) == ^^unsigned);

constexpr auto charge = typename §(result_type)[:§(result)result:]{42};
constexpr auto adjustment = typename §(refund_type)[:§(refund)refund:]{5};
static_assert(charge.§(cents)cents - adjustment.§(credit)credit == 37);

namespace billing {
constexpr auto decode = []<class T>(T value)
    -> [:meta::access_context::current().scope() == ^^billing ? ^^T : ^^Refund:]
    requires (meta::is_namespace(meta::access_context::current().scope())) {
    return value;
};
}
static_assert(billing::decode(charge).§(decoded)cents == 42);

template<class T>
struct Receipt;
constexpr auto receipt = ^^§(receipt_template)Receipt;
static_assert(meta::source_location_of(receipt).line() == __LINE__ - 2);

template<class T>
struct Receipt {
    T cents;
};
static_assert(meta::source_location_of(receipt).line() == __LINE__ - 3);

consteval {
    meta::define_aggregate(^^Receipt<Charge>, {
        meta::data_member_spec(^^unsigned, {.name = "cents"}),
    });
}
constexpr auto value = ^^Receipt<Charge>::§(generated)cents;
static_assert(Receipt<Charge>{42}.§(use)cents == Receipt<long>{42}.§(primary)cents);
static_assert(Receipt<Charge>{42}.§(splice)[:value:] == 42);

template<meta::info T>
concept Envelope = requires {
    typename std::enable_if_t<meta::tuple_size(T) == 2>;
    typename std::enable_if_t<(meta::variant_size(meta::tuple_element(1, T)) > 0)>;
};
static_assert(Envelope<^^Message>);
static_assert(!Envelope<^^Payload>);
static_assert(!Envelope<^^std::tuple<Code, Charge>>);

template<meta::info T, unsigned I>
concept Decodable = requires {
    typename std::integral_constant<meta::info, meta::variant_alternative(I, meta::tuple_element(1, T))>;
};
static_assert(Decodable<^^Message, 1>);
static_assert(!Decodable<^^Message, 2>);
static_assert(!Decodable<^^std::tuple<Code>, 0>);

constexpr const Charge& fallback = Charge{42};
constexpr auto& default_charge = meta::extract<const Charge&>(^^§(fallback)fallback);
static_assert(&default_charge == &fallback && default_charge.§(default_cents)cents == 42);
constexpr auto fallback_object = meta::object_of(^^fallback);
static_assert(&[:§(object)fallback_object:] == &fallback);
static_assert([:fallback_object:].§(object_cents)cents == 42);

template<unsigned Amount>
constexpr Charge local_charge() {
    constexpr Charge item{Amount};
    constexpr const auto& selected = fallback;
    static_assert(meta::object_of(^^§(selected)selected) == fallback_object);
    static_assert(meta::constant_of(^^§(item)item) == meta::reflect_constant(Charge{Amount}));
    return meta::extract<Charge>(^^item);
}
static_assert(local_charge<37>().§(local_cents)cents == 37);

template<unsigned N> requires (N > 0)
struct Batch {
    Charge entries[N];
};

consteval meta::info expired_count() {
    constexpr unsigned count = 2;
    return ^^count;
}

template<auto> struct Schema {};
template<meta::info Count>
concept ValidBatch = requires {
    typename Schema<meta::substitute(^^§(batch_template)Batch, {Count})>;
};

static_assert(!ValidBatch<expired_count()>);
static_assert(!ValidBatch<meta::reflect_constant(0u)>);
static_assert(ValidBatch<meta::reflect_constant(2u)>);

template<meta::info Count>
concept ReadableCount = requires {
    typename Batch<meta::extract<unsigned>(Count)>;
};
static_assert(!ReadableCount<expired_count()>);
static_assert(ReadableCount<meta::reflect_constant(2u)>);

void prepare_batch() {
    constexpr unsigned count = 2;
    static_assert(meta::can_substitute(^^Batch, {^^§(count)count}));
    constexpr auto batch = meta::substitute(^^Batch, {^^count});
    constexpr typename [:batch:] items{{charge, charge}};
    static_assert(items.§(entries)entries[1].§(batch_cents)cents == 42);
}

struct AmountName {
    constexpr operator std::string() const { return "amount"; }
    constexpr explicit operator std::string_view() const { return "preview"; }
};
struct CurrencyName {
    constexpr operator std::u8string() const { return u8"币种"; }
    constexpr explicit operator std::u8string_view() const { return u8"preview"; }
};
struct Summary;
consteval {
    meta::define_aggregate(^^Summary, {
        meta::data_member_spec(^^unsigned, {.name = u8R"fee(§(raw_name)fee)fee", .bit_width = 8}),
        meta::data_member_spec(^^unsigned, {.bit_width = 0}),
        meta::data_member_spec(^^unsigned, {.name = u8"u8"}),
        meta::data_member_spec(^^unsigned, {.name = AmountName{}}),
        meta::data_member_spec(^^unsigned, {.name = CurrencyName{}}),
    });
}
static_assert(meta::bit_size_of(^^Summary::fee) == 8);
static_assert(meta::nonstatic_data_members_of(^^Summary, meta::access_context::current())[1] == ^^Summary::u8);
static_assert(Summary{7, 42}.§(raw_use)fee == 7);
static_assert(Summary{7, 42}.§(prefix_use)u8 == 42);
static_assert(Summary{7, 42, 12, 3}.amount == 12);
static_assert(Summary{7, 42, 12, 3}.币种 == 3);

template<class T>
struct Factory {
    static constexpr T make(unsigned value) noexcept(__is_trivially_copyable(T)) {
        return T{value};
    }
};
constexpr auto factory = meta::constant_of(meta::members_of(
    ^^Factory<Charge>, meta::access_context::current())[0]);
static_assert(meta::type_of(factory) == ^^Charge (*)(unsigned) noexcept);
static_assert(noexcept([:factory:](42)));
static_assert(§(factory_call)[:§(factory)factory:](42).§(factory_cents)cents == 42);

class Account {
    Charge pending{5};
public:
    class Audit {
        unsigned key = 7;
        friend consteval meta::access_context permissions(Audit);
    };
    Charge published{42};
};
consteval meta::access_context permissions(Account::Audit) {
    return meta::access_context::current();
}
constexpr auto audit = permissions(Account::Audit{});
static_assert(meta::has_inaccessible_nonstatic_data_members(^^Account, audit));
static_assert(!meta::has_inaccessible_nonstatic_data_members(^^Account::Audit, audit));
static_assert(meta::nonstatic_data_members_of(^^Account, audit).size() == 1);
constexpr auto public_column = meta::nonstatic_data_members_of(^^Account, audit).front();
static_assert(public_column == ^^Account::§(published)published);
static_assert(Account{}.§(public_splice)[:public_column:].§(public_cents)cents == 42);

template<class T>
class Statement : private T {
    T reserved{5};
    friend consteval meta::access_context reviewer(Statement*) {
        return meta::access_context::current();
    }
public:
    T billed{42};
};
using Bill = Statement<Charge>;
constexpr auto review = reviewer(static_cast<Bill*>(nullptr));
static_assert(meta::has_inaccessible_bases(^^Bill, audit));
static_assert(!meta::has_inaccessible_bases(^^Bill, review));
constexpr auto statement = meta::dealias(^^Bill);
static_assert(meta::has_inaccessible_nonstatic_data_members(^^Charge, audit.via(statement)));
static_assert(!meta::has_inaccessible_nonstatic_data_members(^^Charge, review.via(statement)));
static_assert(meta::has_inaccessible_nonstatic_data_members(^^Bill, audit));
static_assert(!meta::has_inaccessible_nonstatic_data_members(^^Bill, review));
constexpr auto external = meta::nonstatic_data_members_of(^^Bill, audit).front();
constexpr auto internal = meta::nonstatic_data_members_of(^^Bill, review).front();
static_assert(Bill{}.§(billed)[:external:].§(billed_cents)cents == 42);
static_assert(Bill{}.§(reserved)[:internal:].§(reserved_cents)cents == 5);

template<template<class> class... Steps>
struct Pipeline {};
template<class T> using Input = const T&;
template<template<class> class... Stages>
consteval meta::info pipeline() {
    return meta::substitute(^^Pipeline, {^^§(stages)Stages...});
}
constexpr auto plan = pipeline<§(input_stage)Input, Factory>();
static_assert(plan == ^^Pipeline<Input, Factory>);
constexpr auto builder = meta::template_arguments_of(plan)[1];
static_assert(builder == ^^Factory);
using BuildCharge = [:meta::substitute(builder, {^^Charge}):];
static_assert(BuildCharge::§(build)make(42).§(pipeline_cents)cents == 42);

struct AuditedSummary : Summary {
    unsigned fee;
};
constexpr auto summary = ^^Summary;
constexpr AuditedSummary record{{7, 42, 12, 3}, 9};
static_assert(record.[:§(summary)summary:]::§(base_fee)fee == 7);
static_assert((&record)->[:summary:]::fee == 7 && record.§(audit_fee)fee == 9);

consteval meta::access_context capture(meta::access_context ctx = meta::access_context::current()) {
    return ctx;
}
struct Request {
    meta::access_context context = capture();
};
consteval meta::info owner(Request request = {}) {
    return request.context.scope();
}
template<class T>
struct Journal {
    using Entry = typename [:meta::template_arguments_of(owner())[0]:];
    Entry entry;
};
constexpr Journal<Charge> journal{{42}};
static_assert(journal.§(journal_entry)entry.§(journal_cents)cents == 42);
static_assert(__is_same(Journal<Refund>::§(journal_type)Entry, Refund));
