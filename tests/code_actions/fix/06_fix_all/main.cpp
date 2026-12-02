namespace detail {
int value;
}

#define FEATURE 1

#if FEATURE
int first() { return 1; }
#endif FEATURE

#if FEATURE
int §(second)second() { return 2; }
#endif FEATURE

namespace short_name = detail;
using detail::value;
