[[§(nodiscard)nodiscard]] int compute();
[[§(deprecated)deprecated(§(message)"use v2")]] void old_func();
[[§(maybe_unused)maybe_unused]] int counter = 0;

struct [[§(vendor)gnu::§(packed)packed]] Packed {};

__attribute__((§(gnu_style)noinline)) void slow();
[[§(using_prefix)using §(using_vendor)gnu: §(using_attr)hot]] void warm();
