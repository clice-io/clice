// Designated initializer completion inside braced array, single-array
// aggregate (std::array), and initializer_list initializers.
namespace std {
template <typename T>
class initializer_list {
    const T* first;
    unsigned long len;

public:
    constexpr initializer_list() noexcept : first(nullptr), len(0) {}
};
}  // namespace std

struct Entry {
    const char* long_name;
    char short_name;
    int flags;
};

struct Outer {
    Entry entries[2];
    int count;
};

template <typename T, int N>
struct Array {
    T elems[N];
};

template <typename T>
struct Vec {
    Vec();
    Vec(unsigned long n, const T& val = T());
    Vec(std::initializer_list<T> il);
};

struct OnlyIL {
    int dummy;
    OnlyIL(std::initializer_list<Entry>);
};

struct FallbackMulti {
    FallbackMulti(std::initializer_list<int>);
    FallbackMulti(const char*, Entry);
};

struct FallbackDesignated {
    FallbackDesignated(std::initializer_list<int>);
    FallbackDesignated(Entry, Entry);
};

struct ConfigCtor {
    ConfigCtor(std::initializer_list<int>);
    ConfigCtor(int count, Entry entry);
};

struct NestedEntry {
    Entry nested;
};

struct ConfigNested {
    ConfigNested(std::initializer_list<int>);
    ConfigNested(int count, NestedEntry entry);
};

struct Other {
    int alpha;
    int beta;
};

struct FallbackRecord {
    FallbackRecord(std::initializer_list<Other>);
    FallbackRecord(Entry, Entry);
};

struct NamedInt {
    int name;
    int only_int;
};

struct NamedStr {
    const char* name;
    int only_str;
};

struct FallbackFieldType {
    FallbackFieldType(std::initializer_list<NamedInt>);
    FallbackFieldType(NamedStr, NamedStr);
};

template <bool On>
struct ConstrainedIL {
    ConstrainedIL(std::initializer_list<Entry>)
        requires On;
    ConstrainedIL(Other);
};

struct BothAgg {
    BothAgg(std::initializer_list<Entry>);
    BothAgg(Other);
};

struct AmbiguousIL {
    AmbiguousIL(std::initializer_list<Entry>);
    AmbiguousIL(std::initializer_list<Other>);
};

template <typename T>
struct DepBox {
    int primary;
};

template <typename T>
struct DepBox<T*> {
    int stride;
};

typedef Entry Entries[2];

void take_ref(const Entry (&arr)[2]);
void take_il(std::initializer_list<Entry>);
void take_vec(Vec<Entry>);

template <typename T, int N>
void dep_array() {
    DepBox<T*> items[N] = {{ .§(dependent_array) }};
}

void use() {
    const Entry options[] = {{ .long_name = "quiet", .§(const_array) }};
    const Entry ordered[] = {{ .short_name = 'q', .§(after_second_field) }};
    const Entries typed = {{ .§(typedef_array) }};
    Entry grid[2][2] = {{{ .§(multidim_array) }}};
    Entry pair[] = { { .long_name = "a" }, { .§(second_element) } };
    Outer outer = { .entries = {{ .§(member_array) }} };
    Outer pos_outer = { {{ .§(positional_member_array) }} };
    const Entry (&ref)[2] = {{ .§(array_ref) }};
    take_ref({{ .§(array_ref_param) }});
    Entry bad[] = { .§(missing_inner_brace) };

    Array<Entry, 2> braced = {{{ .§(array_braced) }}};
    Array<Entry, 2> elided = { Entry{ .long_name = "a" }, { .§(array_elided_second) } };
    Array<Entry, 2> bad_elided = {{ .§(array_bad_elided) }};
    Array<Entry, 2> excess = { { { .long_name = "a" } }, { .§(array_excess_braced) } };
    Array<Entry, 2> overflow = { Entry{}, Entry{}, { .§(array_overflow) } };
    Array<Entry, 2> single_brace = { .§(array_single_brace) };

    std::initializer_list<Entry> list = {{ .§(direct_init_list) }};
    take_il({{ .§(param_init_list) }});
    Vec<Entry> vec_first = {{ .long_name = "a", .§(init_list_ctor_first) }};
    Vec<Entry> vec_second = { { .long_name = "a" }, { .§(init_list_ctor_second) } };
    take_vec({{ .§(init_list_ctor_param) }});
    Vec<Entry> vec_count = { 2, { .§(init_list_fallback_ctor) } };
    FallbackMulti multi = { "hi", { .§(init_list_fallback_multi) } };
    FallbackMulti multi_braced = { { "hi" }, { .§(init_list_fallback_braced) } };
    FallbackDesignated desig_first = { { .§(init_list_fallback_first) } };
    FallbackDesignated desig = { { .long_name = "a" }, { .§(init_list_fallback_designated) } };
    ConfigCtor cfg = { 2, { .§(init_list_fallback_convertible_first) } };
    ConfigNested cfg_nested = { 2, { .nested = { .§(init_list_fallback_nested) } } };
    FallbackRecord rec = { { .long_name = "a" }, { .§(init_list_fallback_record) } };
    FallbackFieldType field_type = { { .name = "text" }, { .§(init_list_fallback_field_type) } };
    ConstrainedIL<false> constrained = {{ .§(init_list_constrained_false) }};
    BothAgg both = { { .§(init_list_both_aggregates) } };
    OnlyIL only_il = {{ .§(only_init_list_ctor) }};
    AmbiguousIL ambig = {{ .§(ambiguous_init_list) }};
}
