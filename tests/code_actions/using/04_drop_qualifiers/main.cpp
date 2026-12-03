namespace geo {

struct Point {
    int x;
};

}  // namespace geo

§(declaration)using geo::Point;

int walk() {
    geo::Point start{0};
    ::geo::Point end{1};
    return start.x + end.x;
}
