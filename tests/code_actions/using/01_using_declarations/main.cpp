namespace geo {

struct Point {
    int x;
    int y;
};

int distance(Point from, Point to);

namespace units {
struct Meter {};
}  // namespace units

}  // namespace geo

§(directive)using namespace geo;

int walk() {
    Point start{0, 0};
    Point end{3, 4};
    units::Meter step;
    (void)step;
    return distance(start, end);
}
