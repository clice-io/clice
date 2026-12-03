int area(int width, int height) { return width * height; }
#define WIDE(height) area(10, height)
int (*pointer)(int, int) = &area;
int main() { return area(2, 3) + WIDE(4); }
