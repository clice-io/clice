#define NODISCARD [[nodiscard]]
#define DEPRECATED(message) [[deprecated(message)]]
#define PACKED __attribute__((packed))
#define HOT_PATH __attribute__((hot, noinline))
#define FORCE_INLINE static inline __attribute__((always_inline))
#define NESTED_INLINE FORCE_INLINE __attribute__((hot))
#define FORCE_WRAP(x) x static inline
#define WRAP_ATTR(x) x __attribute__((hot))
#define WITH_TYPE my_int __attribute__((cold))
#define WITH_TAG Empty __attribute__((cold))
#define ALIGNED_TYPE my_int __attribute__((aligned(8)))
#define FORCE_ANNOTATE static inline __attribute__((annotate("")))

namespace written_attributes {
NODISCARD int §(macro_attribute)compute();

DEPRECATED("use run_v2") void §(macro_arguments)run();

struct PACKED §(macro_on_class)Header {
    char tag;
    int size;
};

HOT_PATH void §(macro_group)spin();

[[nodiscard]] __attribute__((cold)) int §(mixed_syntaxes)rarely();

void §(after_signature)fail() __attribute__((noreturn, cold));

int §(after_declarator)counter [[maybe_unused]] = 0;

int §(braced_after_declarator)braced [[maybe_unused]]{0};

template <typename T> [[nodiscard]] T §(after_template_head)make();

struct Empty {};

struct §(member_attributes)Holder {
    [[no_unique_address]] Empty empty;
    alignas(64) int counter;
    NODISCARD int size() const;
    [[deprecated]] virtual void reset() = 0;
};

[[using gnu: noinline, §(using_prefix)hot]] void tuned();

[[using gnu: used, §(using_arguments)aligned(8)]] static int §(using_declaration)aligned_value;

FORCE_INLINE int §(macro_with_specifiers)twice(int x) {
    return x * 2;
}

NESTED_INLINE int §(nested_macro_with_specifiers)thrice(int x) {
    return x * 3;
}

FORCE_WRAP(NODISCARD) int §(macro_arg_specifier_outer)quadruple(int x) {
    return x * 4;
}

FORCE_WRAP(__attribute__((hot))) int §(raw_arg_specifier_outer)quintuple(int x) {
    return x * 5;
}

WRAP_ATTR(FORCE_INLINE) int §(macro_arg_specifier_inner)sextuple(int x) {
    return x * 6;
}

WRAP_ATTR(NODISCARD) int §(macro_arg_attributes_only)septuple(int x);

using my_int = int;
WITH_TYPE §(macro_with_type)typed_result();
HOT_PATH my_int §(macro_before_typedef)typed_spin();
typedef ALIGNED_TYPE §(typedef_with_type)aligned_my_int;
written_attributes::WITH_TYPE §(qualified_macro_with_type)qualified_result();
struct WITH_TAG §(elaborated_macro_with_type)elaborated_result();
typedef written_attributes::ALIGNED_TYPE §(qualified_typedef_with_type)qualified_aligned;
FORCE_ANNOTATE int §(required_empty_string_attr)annotated(int x) {
    return x;
}

#pragma clang attribute push(__attribute__((cold)), apply_to = function)
void §(pragma_region)rarely_called();
#pragma clang attribute pop

/* note */ #pragma clang attribute push(__attribute__((cold)), apply_to = function)
void §(commented_pragma)seldom_called();
#pragma clang attribute pop

#pragma clang attribute push( \
    __attribute__((cold)), apply_to = function)
void §(continued_pragma)never_called();
#pragma clang attribute pop
}
