// A directive whose namespace nominates another, a literal operator the
// directive brings, and a call through a dependent name keep the directive.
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
