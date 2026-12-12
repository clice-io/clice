module clice;

import :feature.hover;
import :unittests.utils;
import :unittests.utils.tester;

namespace clice::testing {

namespace {

ZEST_SUITE(hover, Tester) {

ZEST_CASE(reflection_and_expansion) {
    add_focus("main.cpp", R"cpp(
#include <meta>
struct Record {};
template<class T, class U = T> using Alias = int;
template<class T> consteval auto reflect_alias() { return ^^Alias<§(parameter)T>; }
static_assert(reflect_alias<Record>() == ^^Alias<§(written)Record, Record>);
constexpr auto §(value)r = §(operator)^^§(operand)Record;
static_assert(std::meta::is_type(r));
void f() {
    template §(loop)for (constexpr auto i : {^^int, ^^Record}) {
        static_assert(std::meta::is_type(i));
    }
}
)cpp");
    ZASSERT(compile_driver("-std=c++26 -freflection"));
    ZASSERT(!unit->context().getDiagnostics().hasErrorOccurred());
    auto parameter = feature::hover_info(*unit, point("parameter"));
    ZASSERT(parameter);
    ZEXPECT(parameter->name == "T");
    auto written = feature::hover_info(*unit, point("written"));
    ZASSERT(written);
    ZEXPECT(written->name == "Record");
    auto info = feature::hover_info(*unit, point("operator"));
    ZASSERT(info);
    ZEXPECT(info->name == "^^");
    ZEXPECT(info->definition == "Record");
    auto operand = feature::hover_info(*unit, point("operand"));
    ZASSERT(operand);
    ZEXPECT(operand->name == "Record");
    auto value = feature::hover_info(*unit, point("value"));
    ZASSERT(value);
    ZEXPECT(value->value == "^^Record");
    auto loop = feature::hover_info(*unit, point("loop"));
    ZASSERT(loop);
    ZEXPECT(loop->value == "2 iterations");
}

/// No case holds a byte outside UTF-8: its sources and the protocol are UTF-8.
ZEST_CASE(expansion_cut_outside_utf8) {
    // A byte outside UTF-8 counts as a character: a line of them is cut
    // past 4096.
    add_focus("main.cpp",
              "#define TEXT R\"(" + std::string(5000, '\xA0') + ")\"\nconst char* text = §TEXT;\n");
    ZASSERT(compile());
    auto info = feature::hover_info(*unit, nameless_points()[0]);
    ZASSERT(info);
    ZEXPECT(info->expansion.size() > 4000);
}

};  // ZEST_SUITE(hover)

}  // namespace

}  // namespace clice::testing
