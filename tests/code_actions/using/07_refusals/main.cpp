// A directive brings what its namespace's own directives nominate too; a
// literal operator it brings and a call through a dependent name keep it.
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
}  // namespace algorithms

template <class T>
int dependent(T value) {
    §(dependent)using namespace algorithms;
    return measure(value);
}
