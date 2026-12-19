struct WireEntry;
consteval {
    decltype(^^int) fields[] = {
        __builtin_meta_data_member_spec(^^int, "amount", ALIGNMENT, -1, false),
    };
    __builtin_meta_define_aggregate(^^WireEntry, fields, 1);
}
