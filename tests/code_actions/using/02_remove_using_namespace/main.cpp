namespace geo {

struct Point {
    int x;
    int y;
};

int distance(Point from, Point to);

}  // namespace geo

int walk() {
    §(directive)using namespace geo;
    Point start{0, 0};
    return distance(start, Point{3, 4});
}

int other() {
    return 0;
}
