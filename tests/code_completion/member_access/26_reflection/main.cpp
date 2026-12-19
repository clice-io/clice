#include "schema.hpp"

constexpr auto row = ^^::Inv§(global)oice;
static_assert(^^::template Bal§(family)ance == balance);
static_assert(^^Balance<int>::template Bal§(injected_family)ance == balance);
constexpr auto customer = ^^Invoice::cust§(member)omer_id;
constexpr auto capacity = [:pol§(selector)icy:]::bat§(qualified)ch_size;
constexpr unsigned read(Invoice invoice) {
    return invoice.[:ke§(field)y:];
}
static_assert(read({1, 2}) == 2 && capacity == 8);

alignas(64) constexpr Invoice invoices[] = {{7, 42}};
static_assert(__builtin_meta_alignment_of(records) == 64);
static_assert(sizeof([:records:]) == sizeof(invoices));
static_assert([:records:][0].inv§(element)oice_id == 42);

constexpr auto subtotal = ^^[:ledger:]::sub§(column)total;
constexpr unsigned total(LedgerRow entry) {
    return entry.[:subtotal:] + entry.税§(tax)额;
}
static_assert(total({40, 2}) == 42);

static_assert(&[:packet_storage:].seq§(sequence)uence == &Packet::sequence);

constexpr auto line_type = __builtin_meta_remove_cv(
    __builtin_meta_remove_extent(__builtin_meta_type_of(records)));
constexpr auto reassign(unsigned customer_id) {
    typename [:line_type:] line = invoices[0];
    line.cust§(writable)omer_id = customer_id;
    return line;
}
static_assert(reassign(3).customer_id == 3);

static_assert([:normalized:].cou§(normalized_count)nt == capacity);
template<BatchSize Size>
struct Batch {
    Invoice lines[Size.count];
};
constexpr Batch<([:normalized:])> batch{};
static_assert(sizeof(batch.li§(batch_lines)nes) == capacity * sizeof(Invoice));

template<template<class> class... Columns>
consteval auto first_column() {
    decltype(^^int) columns[] = {^^Colu§(column_pack)mns...};
    return columns[0];
}
template<class T> using Key = T*;
template<class T> using Value = const T&;
static_assert(first_column<Key, Value>() == ^^Key);

template<unsigned I, class... Rows>
constexpr auto select_row(Rows... rows) {
    using Selected = [:^^Rows...[I]:];
    return Selected{rows...[I]};
}
constexpr auto selected = select_row<1>(LedgerRow{40, 2}, invoices[0]);
static_assert(selected.invo§(selected_row)ice_id == 42);

template<auto SelectedPolicy>
constexpr unsigned configured_size() {
    namespace Config = [:Sele§(namespace_operand)ctedPolicy:];
    namespace Active = Conf§(namespace_alias)ig;
    static_assert(Config::batch_size == Active::batch_size);
    return Active::batch_size;
}
static_assert(configured_size<policy>() == capacity);

constexpr Statement statement{{40, 2}, {42}, 7};
static_assert(statement.[:led§(base_scope)ger:]::sub§(base_field)total == 40);
static_assert((&statement)->template [:bal§(base_template)ance:]<long>::amo§(base_amount)unt == 42);

template<auto Family, class... Currencies>
struct MultiBalance : [:Fam§(base_pack)ily:]<Currencies>... {
    constexpr MultiBalance(Currencies... amounts) : [:Family:]<Curr§(init_pack)encies>{amounts}... {}
};
constexpr MultiBalance<balance, int, long> portfolio{12, 42};
using Portfolio = MultiBalance<balance, int, long>;
static_assert(^^Portfolio::template Bal§(inherited_family)ance == balance);
template<class T> consteval auto rebind() {
    return ^^T::template §(rebound)Balance<unsigned>;
}
static_assert(rebind<Portfolio>() == ^^Balance<unsigned>);
template<class T> consteval bool describes_balance() {
    return ^^T::Curr§(currency)ency == (^^Balance<unsigned>::Currency) &&
           ^^T::For§(format)mat == ^^Balance<unsigned>::Format;
}
static_assert(describes_balance<Balance<unsigned>>());
static_assert(portfolio.template [:balance:]<long>::amo§(packed_amount)unt == 42);

using AmountField = long Balance<long>::*;
constexpr auto amount_field = *static_cast<const AmountField*>(
    __builtin_meta_extract(^^template [:balance:]<long>::amo§(extracted_amount)unt, ^^AmountField));
static_assert(portfolio.*amount_field == 42);

template<class T>
constexpr auto deposit(T amount) {
    typename [:bal§(deduction_template)ance:] result{amount};
    return result;
}
static_assert(deposit(42L).amo§(deduced_amount)unt == 42);

struct Entry {
    Invoice invoice;
    LedgerRow totals;
};
template<auto Field, class Row>
constexpr unsigned invoice_number(Row row) {
    return row.[:Field:].inv§(bound_invoice)oice_id;
}
static_assert(invoice_number<^^Entry::invoice>(Entry{{1, 42}, {}}) == 42);

using Info = decltype(^^int);
consteval Info column_type(Info field) {
    return __builtin_meta_remove_cvref(__builtin_meta_type_of(field));
}
template<class Record, unsigned Index, class Tag>
struct Projection {
    static constexpr auto field = __builtin_meta_nonstatic_data_member_at(^^Record, Index);
    using type = typename [:column_type(field):];
};
template<class Tag>
unsigned summarize(typename Projection<Entry, 0, Tag>::type invoice,
                   typename Projection<Entry, 1, Tag>::type totals) {
    return invoice.inv§(projected_id)oice_id + totals.sub§(projected_total)total;
}

template<class Tag, Info... Fields>
struct RecordView {
    using last = typename [:column_type(Fields...[sizeof...(Fields) - 1]):];
};

template<class Tag, class... Records>
struct Source {
    using header = typename [:^^Records...[0]:];
};

template<class Tag>
unsigned amount(typename RecordView<Tag, ^^Entry::invoice, ^^Entry::totals>::last totals,
                typename Source<Tag, Invoice, LedgerRow>::header invoice) {
    return totals.sub§(last_field)total + invoice.inv§(first_record)oice_id;
}

struct Report {
    LedgerRow original;
    Statement revised;
};
struct Adjustment {
    long subtotal;
};
template<class T> inline constexpr Info active = ^^T::original;
template<> inline constexpr Info active<Report> = ^^Report::revised;
template<Info Selection> requires (__builtin_meta_is_type(Selection))
consteval Info snapshot_type() {
    return __builtin_meta_remove_cvref(Selection);
}
template<Info Selection> requires (!__builtin_meta_is_type(Selection))
consteval Info snapshot_type() {
    return column_type(Selection);
}
template<class T, class Tag, class... Overrides>
struct Snapshot {
    static constexpr Info records[] = {^^Overrides..., snapshot_type<active<T>>()};
    using type = typename [:records[1]:];
};
template<class Tag>
long charge(typename Snapshot<Report, Tag, Invoice>::type snapshot) {
    return snapshot.sub§(active_total)total;
}
