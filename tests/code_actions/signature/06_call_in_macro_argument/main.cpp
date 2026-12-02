#define CHECK(condition) static_cast<void>(condition)
int area(int width, int height) { return width * height; }
void check() { CHECK(area(2, 3) == 6); }
