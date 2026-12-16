import ledger;

static_assert(__builtin_meta_member_at(policy, 1) == decltype(policy){});
static_assert(§(scope)[:§(policy)policy:]::§(rows)rows == 8);
static_assert(__builtin_meta_has_module_linkage(counter_key));
unsigned &next_counter() { return §(counter)[:§(counter_key)counter_key:]; }
static_assert(read<Invoice::§(key)key>(Invoice{42}) == 42);
static_assert(Invoice{42}.§(field)[:Invoice::key:] == 42);

static_assert(^^::template §(entry_template)Entry == __builtin_meta_template_of(entry));
static_assert(^^::template §(entry_type)Entry<long> == entry);
constexpr auto amount = __builtin_meta_nonstatic_data_member_at(entry, 0);
static_assert(Entry<long>{42}.§(amount)[:amount:] == 42);
static_assert(§(wire)WireEntry{1, 42}.§(generated)[:§(selector)wire_amount:] == 42);
static_assert(Table<int>::§(row)Row{42}.§(balance)[:Table<int>::§(balance_key)balance:] == 42);
static_assert(typename §(row_type)[:§(row_ref)signed_row:]{42}.§(row_member)[:§(row_field)signed_balance:] == 42);
static_assert(Table<double>::Row{1.5}.§(real_balance)balance == 1.5);
static_assert(Audit{{42}}.[:§(payload)payload:].§(sequence)[:§(serial)serial:] == 42);
constexpr auto total = ^^§(specialized)Entry<int>::§(total_field)amount;
static_assert(Entry<int>{1, 42}.§(total_splice)[:total:] == 42);
static_assert(Entry<long>{42}.§(ordinary)amount == 42);
constexpr auto opening_balance = __builtin_meta_substitute(§(factory)opening_template, nullptr, 0);
static_assert(§(call)[:§(function)opening_balance:]() == 42);
constexpr auto restored = __builtin_meta_substitute(
    __builtin_meta_template_of(§(reader)reader), &§(argument)reader_argument, 1);
static_assert(restored == reader && §(restored_call)[:restored:](Invoice{42}) == 42);
constexpr auto paid = __builtin_meta_enumerator_at(protocol::§(states)states, 1);
constexpr auto revision = __builtin_meta_member_at(^^§(protocol)protocol, 2);
constexpr auto balance = __builtin_meta_member_at(^^protocol::Account, 1);
static_assert(__builtin_meta_alignment_of(^^protocol::Account::§(aligned_total)total) == 64);
static_assert(§(paid)[:paid:] == 2 && §(revision)[:revision:] == 1);
unsigned current_balance() { return §(balance_call)[:balance:](); }
static_assert(__builtin_meta_is_defaulted(assign_key));
void update(LedgerKey& key, const LedgerKey& source) {
    key.§(assign)[:§(assignment)assign_key:](source);
}
constexpr auto key_arg = __builtin_meta_template_argument_at(§(selected)selected_key, 0);
static_assert(__builtin_meta_type_of(key_arg) == ^^const LedgerKey*);
constexpr auto lookup = __builtin_meta_substitute(^^§(lookup_template)key_number, &key_arg, 1);
static_assert(lookup == selected_key && §(lookup_call)[:lookup:]() == 42);
static_assert(__builtin_meta_is_override(strict) && __builtin_meta_is_explicit(strict));
bool approved(const Approval& item) {
    return item.§(virtual_call)[:§(approval)approval:]();
}
bool accepted(const Decision<true>& item) {
    return item.§(override_call)[:§(strict)strict:]();
}
static_assert(__builtin_meta_type_of(rate_table) == ^^const unsigned[3]);
static_assert(__builtin_meta_alignment_of(rate_storage) == 64);
static_assert(§(rates)[:§(rate_table)rate_table:][1] == 12);
static_assert(§(array_object)[:§(rate_storage)rate_storage:][2] == 18);
template<auto R> constexpr auto configured_rows() {
    namespace Config = [:§(operand)R:];
    namespace Current = §(alias)Config;
    return §(copy)Current::§(dependent_rows)rows;
}
static_assert(configured_rows<policy>() == 8);

constexpr posting::Row row{{{12}}, {{42}}};
constexpr auto debit = __builtin_meta_template_argument_at(posting::§(columns)columns, 0);
constexpr auto credit = __builtin_meta_template_argument_at(posting::columns, 1);
constexpr auto read_credit = __builtin_meta_template_argument_at(posting::columns, 2);
static_assert(row.*§(debit_field)[:debit:] == 12);
static_assert(row.*§(credit_field)[:§(credit_arg)credit:] == 42);
static_assert((row.*§(read_method)[:read_credit:])() == 42);

constexpr auto first_end = __builtin_meta_template_argument_at(posting::§(first_limit)first_limit, 0);
constexpr auto next_end = __builtin_meta_template_argument_at(posting::§(next_limit)next_limit, 0);
static_assert(first_end != next_end);
static_assert([:first_end:][-1] == 12);
static_assert(§(last_units)[:§(end_arg)next_end:][-1] == 42);

constexpr WireFlags flags{5, 23};
static_assert(flags.§(low_bits)[:low:] == 5);
static_assert(flags.§(high_bits)[:high:] == 23);

constexpr auto debit_side = ^^posting::Debit;
constexpr auto credit_side = ^^posting::Credit;
static_assert(row.[:§(debit_side)debit_side:]::§(debit_units)units == 12);
static_assert((&row)->[:§(credit_side)credit_side:]::§(credit_read)read() == 42);

constexpr auto read_units = __builtin_meta_substitute(posting::§(unit_reader)unit_reader, &credit_side, 1);
using UnitReader = int (*)(const posting::Credit&);
constexpr auto read_as_pointer = *static_cast<const UnitReader*>(
    __builtin_meta_extract(§(read_units)read_units, ^^UnitReader));
static_assert(read_as_pointer(row) == 42 && §(read_as_splice)[:read_units:](row) == 42);

using Conversion = long (posting::Amount::*)() const;
using Projection = long (*)(const posting::Amount&);
constexpr Conversion convert = &template §(convert_method)[:posting::§(conversion)conversion:]<long>;
constexpr Projection project = &template §(project_method)[:posting::§(projection)projection:]<long>;
static_assert((static_cast<const posting::Credit&>(row).*convert)() == 42);
static_assert(project(static_cast<const posting::Debit&>(row)) == 12);

constexpr auto projector = __builtin_meta_template_argument_at(posting::§(operation)operation, 0);
constexpr auto adapter = __builtin_meta_substitute(
    __builtin_meta_template_of(posting::operation), &§(projector_arg)projector, 1);
static_assert(adapter == posting::operation);
static_assert(§(projector_call)[:§(projector)projector:](static_cast<const posting::Credit&>(row)) == 42);
static_assert(§(adapter_type)[:§(adapter)adapter:]::§(invoke)invoke(static_cast<const posting::Debit&>(row)) == 12);

static_assert(__builtin_meta_member_at(^^§(totals)totals, 0) == total_storage);
static_assert(&§(storage)[:§(storage_key)total_storage:].§(stored_units)units == &totals::§(units)units);
static_assert(!__builtin_meta_is_complete_type(^^posting::§(opaque)Settlement));
static_assert(__builtin_meta_alignment_of(posting::§(pending_object)pending_object) == 64);
static_assert(__builtin_meta_alignment_of(^^posting::§(pending)pending) == 64);
static_assert(Summary{42}.§(count_splice)[:§(count_selector)count_field:] == 42);
static_assert(^^Summary::§(count_decl)count == count_field);
constexpr auto state_type = __builtin_meta_parent_of(§(ready_key)ready_key);
constexpr auto schema_type = __builtin_meta_parent_of(state_type);
static_assert(int(§(state_scope)[:state_type:]::§(ready)ready) == 1);
static_assert(§(schema_scope)[:schema_type:]::§(valid)valid);
static_assert(__is_same(typename [:schema_type:]::§(value_type)value_type, Summary));
