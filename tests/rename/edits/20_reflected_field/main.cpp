#include <version>
static_assert(__cpp_impl_reflection >= 202506L && __cpp_lib_reflection >= 202506L);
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
constexpr auto key_pointer = &§(pointer_splice)[:§(pointer_operand)key:];
static_assert(std::meta::parent_of(key) == ^^Invoice);
using Key = [:std::meta::type_of(key):];

constexpr Key read(Invoice);
constexpr auto read_key = ^^read;

constexpr Key read(Invoice invoice = {7, 42}) {
    return invoice.§(splice)[:§(operand)key:];
}

static_assert(read({7, 42}) == 42);
static_assert(§(call_splice)[:§(read_operand)read_key:](§(default_invoice)) == 42);

constexpr Invoice history[] = {{7, 41}, {7, 42}};
consteval auto pointer_to(auto& entity) {
    return std::meta::constant_of(^^§(entity)entity);
}
constexpr auto records = pointer_to(history);
constexpr auto load_key = pointer_to(read);
static_assert(§(load_splice)[:load_key:](§(records_splice)[:records:][1]) == 42);
constexpr auto latest = std::meta::reflect_object(history[1].[:key:]);
static_assert(&[:latest:] == &history[1].[:key:]);
static_assert(std::meta::source_location_of(latest).line() ==
              std::meta::source_location_of(key).line());

enum class ColumnIndex { customer, invoice };
constexpr auto indices = ^^ColumnIndex;
using enum §(enum_splice)[:§(indices)indices:];

consteval auto column(ColumnIndex index) {
    auto access = std::meta::access_context::unprivileged();
    return std::meta::nonstatic_data_members_of(^^Invoice, access)[static_cast<unsigned>(index)];
}

constexpr auto table = ^^Invoice;
using KeyPointer = Key §(pointer_owner)[:§(pointer_table)table:]::*;
constexpr auto selected = column(invoice);
static_assert(std::is_consteval_only_v<decltype(selected)>);
static_assert(std::meta::source_location_of(selected).line() >
              std::meta::source_location_of(table).line());
static_assert(std::meta::u8identifier_of(selected).ends_with(u8"_id"));
static_assert(std::meta::u8display_string_of(table) == u8"Invoice");

template<std::meta::info Field>
using Column = [:std::meta::type_of(Field):];

constexpr Column<selected> lookup(typename §(type_splice)[:§(table)table:] invoice) {
    return invoice.§(selected)[:selected:];
}

static_assert(lookup({7, 42}) == 42);

struct Audit {
    union { unsigned sequence = 0; unsigned revision; };
};
consteval bool audit_schema() {
    using namespace std::meta;
    constexpr auto access = access_context::unprivileged();
    auto fields = nonstatic_data_members_of(^^Audit, access);
    if (fields.size() != 1 || has_identifier(fields.front()))
        return false;
    for (auto member : members_of(^^Audit, access))
        if (member == fields.front())
            return type_of(member) == parent_of(^^Audit::sequence);
    return false;
}
static_assert(audit_schema());
struct AuditedInvoice : §(inherited)[:§(base_selector)table:], private Audit {
    constexpr explicit AuditedInvoice(Invoice row) : §(initialized)[:table:](row) {}
};
static_assert(lookup(AuditedInvoice{history[1]}) == 42);

consteval auto public_base() {
    using namespace std::meta;
    constexpr auto access = access_context::unprivileged();
    auto bases = bases_of(^^AuditedInvoice, access);
    if (bases.size() != 1 || !has_inaccessible_bases(^^AuditedInvoice, access))
        return info{};
    return bases.front();
}

constexpr auto invoice_base = public_base();
using PublicInvoice = typename §(base_splice)[:std::meta::type_of(invoice_base):];
static_assert(std::meta::is_base(invoice_base) && __is_same(PublicInvoice, Invoice));

template<class T>
concept ColumnValue = __is_integral(T);

template<ColumnValue T, unsigned Capacity>
struct InvoiceColumn {
private:
    using storage_type = T[Capacity];

public:
    using value_type = T;
    enum : unsigned { extent = Capacity };
    storage_type values;

    static consteval auto storage() {
        using namespace std::meta;
        auto access = access_context::current();
        for (auto member : members_of(parent_of(access.scope()), access))
            if (has_identifier(member) && identifier_of(member) == "storage_type")
                return member;
        return info{};
    }

    template<class U>
    constexpr U read(unsigned index) const { return static_cast<U>(values[index]); }

    template<ColumnValue Index>
    constexpr T& operator[](Index index) { return values[index]; }
};

struct InvoiceColumns;
namespace BatchPolicy {
constexpr unsigned rows = 8;
}
constexpr auto policy = ^^BatchPolicy;
namespace ActivePolicy = §(alias_target)[:§(alias_selector)policy:];
constexpr auto active = ^^ActivePolicy;
constexpr auto reflected_rows = §(reflected_rows)^^§(reflected_scope)[:§(reflected_policy)active:]::§(reflected_name)rows;
static_assert([:reflected_rows:] == BatchPolicy::rows);
constexpr unsigned batch_size() {
    §(directive)using namespace §(using_target)[:§(using_selector)active:];
    return rows;
}
constexpr unsigned capacity = batch_size();
template<std::meta::info Policy>
constexpr unsigned configured_rows() {
    namespace Config = [:Policy:];
    namespace Current = §(config_alias)Config;
    static_assert(Current::rows == [:§(scope_selector)Policy:]::§(policy_rows)rows);
    return Config::rows;
}
static_assert(configured_rows<active>() == capacity);
constexpr auto root_scope = ^^::;
static_assert([:§(root_selector)root_scope:]::BatchPolicy::rows == §(qualified_scope)[:§(qualified_selector)active:]::rows);
template<class T> InvoiceColumn(T) -> InvoiceColumn<T, capacity>;
constexpr auto batch = std::meta::reflect_object(capacity);
constexpr auto layout = ^^InvoiceColumn;
template<std::meta::info Layout>
using KeyColumn = [:Layout:]<Key, capacity>;
using StoredKey = typename §(layout_splice)[:§(layout)layout:]<§(key_type)Key, §(extent)capacity>::value_type;
static_assert(__is_same(StoredKey, Key));
static_assert(std::meta::type_order(^^StoredKey, ^^Key) == 0);
constexpr auto storage = KeyColumn<layout>::storage();
static_assert(!std::meta::is_accessible(storage, std::meta::access_context::unprivileged()));
static_assert(std::meta::source_location_of(storage).line() >
              std::meta::source_location_of(layout).line());
using Storage = typename §(storage_splice)[:storage:];
static_assert(__is_same(Storage, Key[capacity]));

consteval bool define_columns(unsigned rows) {
    using namespace std::meta;
    std::vector<info> members;
    for (auto field : nonstatic_data_members_of(table, access_context::current())) {
        if (!extract<bool>(substitute(^^§(column_value)ColumnValue, {type_of(field)})))
            return false;
        auto column = substitute(^^§(column_template)InvoiceColumn, {type_of(field), constant_of(^^§(rows)rows)});
        members.push_back(data_member_spec(column, {.name = identifier_of(field)}));
    }
    auto result = define_aggregate(^^InvoiceColumns, members);
    return is_complete_type(result) &&
           nonstatic_data_members_of(result, access_context::current()).size() == members.size();
}

consteval {
    if (!define_columns(std::meta::extract<unsigned>(batch)))
        __builtin_unreachable();
}

static_assert(!std::meta::can_substitute(^^InvoiceColumn, {^^double, std::meta::reflect_constant(8u)}));
static_assert(std::meta::is_default_constructible_type(^^InvoiceColumns));
static_assert(std::meta::is_replaceable_type(^^InvoiceColumns));
static_assert(std::meta::is_nothrow_relocatable_type(^^InvoiceColumns));
static_assert(std::meta::members_of(^^InvoiceColumns,
                                    std::meta::access_context::unprivileged()).size() == 8);
constexpr auto column_from_schema = std::meta::nonstatic_data_members_of(
    ^^InvoiceColumns, std::meta::access_context::unprivileged())[1];
static_assert(std::meta::source_location_of(^^InvoiceColumns).line() ==
              std::meta::source_location_of(column_from_schema).line());
static_assert(std::meta::type_of(column_from_schema) == std::meta::dealias(^^KeyColumn<layout>));
static_assert(key_pointer == std::meta::extract<KeyPointer>(selected));
constexpr auto row_count = ^^InvoiceColumn<Key, capacity>::extent;
static_assert(KeyColumn<layout>{}.§(enum_member)[:row_count:] == capacity);
constexpr auto arguments_capacity = std::meta::template_arguments_of(
    std::meta::type_of(column_from_schema))[1];
static_assert(std::meta::extract<unsigned>(arguments_capacity) == §(capacity_splice)[:batch:]);

template<class T>
constexpr unsigned column_bytes = sizeof(T) * capacity;

template<class Column>
consteval auto stored_type() {
    return std::meta::dealias(§(dependent)^^Column::value_type);
}

static_assert(stored_type<KeyColumn<layout>>() == std::meta::dealias(^^StoredKey));

template<class T>
void store(InvoiceColumn<T, capacity>& column, T value) {
    column.values[0] = value;
}

constexpr auto width = ^^column_bytes;
constexpr auto key_width = std::meta::substitute(width, {^^StoredKey});
static_assert(std::meta::extract<unsigned>(key_width) == sizeof(Storage));
static_assert(§(key_width_splice)[:key_width:] == sizeof(KeyColumn<layout>));
constexpr auto writer = ^^store;
constexpr auto key_writer = §(specialization)^^§(store)store<§(stored_key)StoredKey>;
static_assert(std::meta::template_of(key_writer) == writer);
static_assert(!std::meta::has_identifier(key_writer) && !std::meta::has_identifier(key_width));
static_assert(std::meta::u8display_string_of(§(writer_value)key_writer).starts_with(u8"store<"));
static_assert(std::meta::display_string_of(§(width_value)key_width) == "column_bytes<unsigned int>");

template<class Column, class Value>
consteval auto reader() {
    return ^^Column::template read<§(value_argument)Value>;
}

constexpr auto key_reader = reader<KeyColumn<layout>, StoredKey>();
template<class T, class Index>
consteval auto subscript() {
    return §(operator_reflection)^^§(column_scope)InvoiceColumn<T, capacity>::template operator[]<§(index_argument)Index>;
}
constexpr auto at = subscript<StoredKey, unsigned>();
constexpr auto member_pointer = std::meta::reflect_constant(key_pointer);
static_assert(template §(bytes_splice)[:§(width)width:]<StoredKey> == sizeof(KeyColumn<layout>));

int main() {
    Invoice row{7, §(latest_splice)[:§(latest)latest:]};
    §(generated_record)InvoiceColumns columns{};
    typename §(deduced)[:layout:] first{row.customer_id};
    columns.§(generated_field)customer_id = first;
    template §(writer_splice)[:§(writer)writer:]<StoredKey>(columns.[:column_from_schema:], row.*§(member_pointer)[:member_pointer:]);
    return columns.customer_id.§(operator_splice)[:at:](0u) == 7 &&
           columns.§(generated_splice)[:column_from_schema:].[:key_reader:](0) == 42 ? 0 : 1;
}
