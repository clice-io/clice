constexpr int kTagLimit = 8;

struct Buffer {
    int* [[clang::§(type_attr)annotate_type("tag", §(type_arg)kTagLimit)]] tagged;
};
