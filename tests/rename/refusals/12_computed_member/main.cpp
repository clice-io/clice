struct Record;
consteval {
    const char* name = "balance";
    decltype(^^int) columns[] = {
        __builtin_meta_data_member_spec(^^unsigned, "§(literal)id", -1, -1, false),
        __builtin_meta_data_member_spec(^^unsigned, name, -1, -1, false),
        __builtin_meta_data_member_spec(^^unsigned, "f\x65" "e", -1, -1, false),
        __builtin_meta_data_member_spec(^^unsigned, "t\x61x", -1, -1, false),
    };
    __builtin_meta_define_aggregate(^^Record, columns, 4);
}
constexpr Record row{7, 42, 8, 3};
static_assert(row.§(computed)balance == 42);
static_assert(row.§(joined)fee - row.§(escaped)tax == 5);

namespace statement {
constexpr auto& [id, balance, fee, tax] = row;
}
constexpr auto storage = __builtin_meta_member_at(^^statement, 0);
static_assert(&§(storage)[:storage:].balance == &statement::§(binding)balance);

enum class State;
consteval {
    using Info = decltype(^^int);
    auto name = __builtin_meta_data_member_spec(^^int, "ready", -1, -1, false);
    auto ready = __builtin_meta_enumerator_spec(name, Info{});
    __builtin_meta_define_enum(^^State, &ready, 1, true);
}
constexpr State initial = State::§(generated)ready;
