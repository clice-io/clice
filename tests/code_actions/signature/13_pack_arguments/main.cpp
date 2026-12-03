// A pack expands to arguments the call does not write apart: the change is
// not made.

int area(int width, int height) { return width * height; }

template <class... Sides>
int forward(Sides... sides) { return area(sides...); }

int use() { return forward(2, 3); }
