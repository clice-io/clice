struct Row {
    int count;
    long price;
};

constexpr auto field = ^^Row::§(target)count;
using Value = [:__builtin_meta_type_of(field):];
Value read(Row row) {
    return row.[:§(selector)field:];
}
auto number = read({});
