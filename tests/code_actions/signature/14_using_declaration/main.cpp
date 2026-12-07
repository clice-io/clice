// A using-declaration names the function without its parameters: nothing
// there changes, and nothing is reported.

namespace geometry {
int area(int width, int height) { return width * height; }
}

using geometry::area;

int use() { return area(2, 3); }
