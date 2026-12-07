int area(int width, int height) { return width * height; }
int (*pointer)(int, int) = &area;
int main() { return area(2, 3); }
