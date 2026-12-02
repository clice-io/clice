// A directive whose namespace nominates another, a literal operator the
// directive brings, a call through a dependent name and an operator only the
// directive finds keep the directive; a closer declaration and a call whose
// arguments' namespaces may add overloads keep their qualifier.
namespace inner {
int helper();
}

namespace outer {
using namespace inner;
int value();
}

namespace literal {
int operator""_px(unsigned long long);
}

§(nominating)using namespace outer;
§(literal)using namespace literal;

int use() {
    return value() + helper() + 3_px;
}

namespace algorithms {
template <class T>
int measure(T) {
    return 1;
}

struct Meter {};
}  // namespace algorithms

template <class T>
int dependent(T value) {
    §(dependent)using namespace algorithms;
    return measure(value);
}

namespace ops {
int operator-(algorithms::Meter);
}  // namespace ops

int negated() {
    §(operator)using namespace ops;
    algorithms::Meter meter;
    return -meter;
}

namespace units {
struct Inch {};

int length(Inch);
int width();
}  // namespace units

§(qualifiers)using units::width;
§(adl_qualifier)using units::length;

int sizes() {
    int width = 2;
    return units::width() + width + units::length(units::Inch{});
}

namespace kinds {
struct Shape {};
}  // namespace kinds

typename kinds::§(typename_use)Shape shape;
