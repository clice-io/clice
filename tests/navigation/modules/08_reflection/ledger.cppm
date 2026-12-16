export module ledger;

namespace Settings {
    export inline constexpr unsigned rows = 8;
    static unsigned cache;
    unsigned counter;
}

export inline constexpr auto policy = ^^Settings;
export inline constexpr auto counter_key = ^^Settings::counter;

export template<class T>
struct Entry {
    T amount;
};

export inline constexpr auto entry = ^^Entry<long>;

export struct WireEntry;
consteval {
    decltype(^^int) fields[] = {
        __builtin_meta_data_member_spec(^^unsigned, "id", -1, 12, false),
        __builtin_meta_data_member_spec(^^long, "amount", 16, -1, false),
    };
    __builtin_meta_define_aggregate(^^WireEntry, fields, 2);
}
export inline constexpr auto wire_amount = ^^WireEntry::amount;

export struct WireFlags;
consteval {
    decltype(^^int) bits[] = {
        __builtin_meta_data_member_spec(^^unsigned, "_", -1, 3, false),
        __builtin_meta_data_member_spec(^^unsigned, "_", -1, 5, false),
    };
    __builtin_meta_define_aggregate(^^WireFlags, bits, 2);
}
export inline constexpr auto low = __builtin_meta_nonstatic_data_member_at(^^WireFlags, 0);
export inline constexpr auto high = __builtin_meta_nonstatic_data_member_at(^^WireFlags, 1);

export template<class T>
struct Table {
    struct Row;
    consteval {
        decltype(^^int) columns[] = {
            __builtin_meta_data_member_spec(^^T, "balance", -1, -1, false),
        };
        __builtin_meta_define_aggregate(^^Row, columns, 1);
    }
    static constexpr auto balance = ^^Row::balance;
};
export inline constexpr auto signed_row = ^^Table<int>::Row;
export inline constexpr auto signed_balance = Table<int>::balance;

export struct Audit {
    union {
        unsigned sequence;
        unsigned revision;
    };
};

export inline constexpr auto payload = __builtin_meta_nonstatic_data_member_at(^^Audit, 0);
export inline constexpr auto serial = ^^Audit::sequence;

export class Invoice {
    unsigned id;

public:
    constexpr Invoice(unsigned id) : id(id) {}
    static constexpr auto key = ^^id;
};

export template<auto Field>
constexpr unsigned read(Invoice invoice) {
    return invoice.[:Field:];
}

consteval {
    decltype(^^int) columns[] = {
        __builtin_meta_data_member_spec(^^unsigned, "id", -1, 12, false),
        __builtin_meta_data_member_spec(^^long, "amount", 16, -1, false),
    };
    __builtin_meta_define_aggregate(^^Entry<int>, columns, 2);
}

export template<class T>
constexpr T opening();
export inline constexpr auto opening_template = ^^opening;
export template<class T = unsigned>
constexpr T opening() {
    return T{42};
}

export inline constexpr auto reader = ^^read<Invoice::key>;
export inline constexpr auto reader_argument = __builtin_meta_template_argument_at(reader, 0);

namespace protocol {
    enum State { queued = 1, settled = 2 };
    export inline constexpr auto states = ^^State;
    export struct Account {
        static unsigned total;
        static unsigned balance();
    };
}

namespace protocol {
    alignas(64) unsigned Account::total;
    unsigned Account::balance() { return total; }
    export inline constexpr unsigned version = 1;
}

export struct LedgerKey {
    unsigned id;
    LedgerKey& operator=(const LedgerKey&);
};
export inline constexpr auto assign_key = ^^LedgerKey::operator=;
inline LedgerKey& LedgerKey::operator=(const LedgerKey&) = default;

export template<const LedgerKey* Key>
constexpr unsigned key_number() {
    return Key->id;
}

template<LedgerKey Key>
consteval auto key_reader() {
    return ^^key_number<&Key>;
}
export inline constexpr auto selected_key = key_reader<LedgerKey{42}>();

export struct Approval {
    virtual explicit operator bool() const = 0;
};

export template<bool Strict>
struct Decision : Approval {
    explicit(Strict) operator bool() const noexcept final { return true; }
};

export inline constexpr auto approval = ^^Approval::operator bool;
export inline constexpr auto strict = ^^Decision<true>::operator bool;

export extern const unsigned rates[];
export inline constexpr auto rate_table = ^^rates;
export inline constexpr auto rate_storage = __builtin_meta_object_of(rate_table);
static_assert(__builtin_meta_type_of(rate_table) == ^^const unsigned[]);
alignas(64) inline constexpr unsigned rates[] = {5, 12, 18};

export namespace posting {
struct Settlement;
extern Settlement pending;
inline constexpr auto pending_object = __builtin_meta_object_of(^^pending);
alignas(64) extern Settlement pending;
struct Amount {
    int units;
    constexpr int read() const { return units; }
    template<class T>
    constexpr T convert() const { return T(units); }
    template<class T>
    constexpr T project(this const Amount& value) { return T(value.units); }
};
inline constexpr auto conversion = ^^Amount::convert;
inline constexpr auto projection = ^^Amount::project;
template<auto F>
struct Operation {
    static constexpr auto invoke = F;
};
inline constexpr auto operation = ^^Operation<&template [:projection:]<long>>;
struct Debit : Amount {};
struct Credit : Amount {};
template<class T>
constexpr auto as_units(const T& value) noexcept { return value.units; }
inline constexpr auto unit_reader = ^^as_units;
static_assert(as_units(Credit{{42}}) == 42);
inline constexpr Amount amounts[] = {{12}, {42}};
template<const int*>
struct Limit {};
inline constexpr auto first_limit = ^^Limit<&amounts[0].units + 1>;
inline constexpr auto next_limit = ^^Limit<&amounts[1].units + 1>;
struct Row : Debit, Credit {};
inline constexpr int Row::*debit = static_cast<int Debit::*>(&Amount::units);
inline constexpr int Row::*credit = static_cast<int Credit::*>(&Amount::units);
inline constexpr int (Row::*read)() const = static_cast<int (Credit::*)() const>(&Amount::read);
template<auto... Fields>
struct Columns {};
inline constexpr auto columns = ^^Columns<debit, credit, read>;
}

export namespace totals {
constexpr auto [units] = posting::Amount{42};
}
export inline constexpr auto total_storage = __builtin_meta_member_at(^^totals, 0);

#define LEDGER_FIELD(Name) unsigned Name;
#define LEDGER_COLUMN(Name) LEDGER_FIELD(Name)
export struct Summary {
    LEDGER_COLUMN(
        count
    )
};
export inline constexpr auto count_field = ^^Summary::count;

export template<class Row>
struct Schema {
    using value_type = Row;
    enum class Status {
        ready = __builtin_meta_parent_of(^^decltype([] {})) == ^^Schema ? 1 : 0
    };
    static constexpr bool valid = requires {
        requires (__builtin_meta_parent_of(^^decltype([](Row) {})) == ^^Schema);
    };
};
export inline constexpr auto ready_key = ^^Schema<Summary>::Status::ready;
