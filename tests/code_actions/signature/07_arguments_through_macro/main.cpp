#define SIZE 2, 3
#define TWICE(x) (x) * 2
int area(int width, int height) { return width * height; }
int first() { return area(SIZE); }
int second() { return area(TWICE(1), 3); }
