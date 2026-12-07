// A call written in a macro's argument is spelled in the file: its
// parentheses hold its commas, and every expansion reads the same text.

#define CHECK(condition) static_cast<void>(condition)
int area(int width, int height) { return width * height; }
void check() { CHECK(area(2, 3) == 6); }
