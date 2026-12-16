import amount;

constexpr Amount value{42};
constexpr auto reader = &template §(method)[:§(selector)convert:]<long>;
static_assert((value.*reader)() == value.§(call)convert<long>());
static_assert(value.template §(bound)[:convert:]<int>() == 42);
