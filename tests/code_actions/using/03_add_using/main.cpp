namespace geo {

struct Point {
    int x;
};

struct Line {
    Point from;
};

}  // namespace geo

int walk() {
    §(qualified)geo::Line line{{0}};
    geo::Line other{{1}};
    return line.from.x + other.from.x;
}
