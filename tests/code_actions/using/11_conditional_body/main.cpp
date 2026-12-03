// A conditional inside the function holding the name leaves the place
// before the function as it is: the using-declaration goes there.
namespace geo {

struct Point {
    int x;
};

}  // namespace geo

int walk() {
#ifdef TRACE
    int traced = 1;
#endif
    §(qualified)geo::Point point{0};
    return point.x;
}
