// A using-declaration hides what the directive leaves visible from outside
// the namespace; a function type takes part in argument-dependent lookup; a
// name declared in a statement's own scope ends with it; a local class may
// hide the namespace's name.
int pick(double) {
    return 1;
}

namespace numbers {
int pick(int) {
    return 2;
}
}  // namespace numbers

namespace user {
§(overloads)using namespace numbers;

int total() {
    return pick(0) + pick(0.5);
}
}  // namespace user

namespace shapes {
struct Square {};

int area(Square (*)()) {
    return 2;
}
}  // namespace shapes

namespace any {
int area(...) {
    return 1;
}
}  // namespace any

shapes::Square make();
int measured = any::§(pointer)area(&make);

namespace geometry {
struct Point {};
}  // namespace geometry

void loop() {
    for(§(loop_alias)typedef geometry::Point P; false;) {}
    geometry::Point point;
}

namespace values {
int x = 1;
}  // namespace values

int read() {
    §(local_class)using namespace values;
    struct values {};
    return x;
}

namespace grow {
int size(int) {
    return 1;
}

namespace self = grow;
}  // namespace grow

§(reopened)using namespace grow;

namespace grow {
int size(double) {
    return 2;
}
}  // namespace grow

int measure() {
    return size(0.5);
}

§(self_alias)using namespace grow::self;

namespace outer {
inline namespace version {
namespace deep {
int depth = 1;
}  // namespace deep
}  // namespace version
}  // namespace outer

int dive() {
    §(inline_namespace)using namespace outer::version::deep;
    return depth;
}

namespace settings {
int level = 1;
}  // namespace settings

int configure() {
    §(local_clash)using namespace settings;
    int read = level;
    int level = 0;
    return read + level;
}

namespace geo {
struct Point {
    int x;
};

int mask = 1;
}  // namespace geo

namespace drawing {
§(trailing)using namespace geo;

auto origin() -> Point {
    return {0};
}

int flipped(int value) {
    return value & ~mask;
}
}  // namespace drawing

namespace shop {
struct Item {};
}  // namespace shop

struct Store {
    §(class_alias)using Entry = shop::Item;
    shop::Item first();
};

shop::Item Store::first() {
    return {};
}

namespace stock {
§(typename_qualifier)using shop::Item;

template <class T>
struct Shelf {
    typename shop::Item item;
};
}  // namespace stock
