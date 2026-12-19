module clice;

import :feature.hover;
import :unittests.utils;
import :unittests.utils.tester;

namespace clice::testing {

namespace {

ZEST_SUITE(hover, Tester) {

ZEST_CASE(reflected_member_selection) {
    add_focus("main.cpp", R"cpp(
#include <meta>
struct Bits { unsigned i : 2, j : 6; };
template<class T> void process();
constexpr auto function = ^^§(function)process<int>;
consteval auto select_field(int n) {
    if (n == 0) return ^^Bits::i;
    if (n == 1) return §(op)^^Bits::§(member)j;
    return decltype(^^int){};
}
constexpr unsigned update() {
    Bits b{};
    b.§(splice)[:§(call)select_field(1):] = 42;
    return b.j;
}
static_assert(update() == 42);
template<std::meta::info Field> constexpr unsigned read(Bits b) {
    return b.[:Field:];
}
static_assert(read<^^Bits::j>({0, 42}) == 42);
using FieldType = §(type)[:std::meta::type_of(^^Bits::j):];
static_assert(__is_same(FieldType, unsigned));
)cpp");
    ZASSERT(compile_driver("-std=c++26 -freflection"));
    ZASSERT(!unit->context().getDiagnostics().hasErrorOccurred());
    auto op = feature::hover_info(*unit, point("op"));
    ZASSERT(op);
    ZEXPECT(op->definition == "Bits::j");
    auto member = feature::hover_info(*unit, point("member"));
    ZASSERT(member);
    ZEXPECT(member->name == "j");
    auto splice = feature::hover_info(*unit, point("splice"));
    ZASSERT(splice);
    ZEXPECT(splice->name == "j");
    auto call = feature::hover_info(*unit, point("call"));
    ZASSERT(call);
    ZEXPECT(call->name == "select_field");
    auto function = feature::hover_info(*unit, point("function"));
    ZASSERT(function);
    ZEXPECT(function->name == "process");
    auto type = feature::hover_info(*unit, point("type"));
    ZASSERT(type);
    ZEXPECT(type->definition == "unsigned int");
}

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
