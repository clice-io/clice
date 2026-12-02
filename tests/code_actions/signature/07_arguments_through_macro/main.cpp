// BOTH expands to SIZE, which expands to two arguments the call does not
// write apart, ALL to what it is given, and SAME passes SIZE on: those
// calls cannot be rewritten, which keeps the change from being made. PICK's
// comma stands in parentheses, and it passes one argument.

#define SIZE 2, 3
#define BOTH SIZE
#define ALL(...) __VA_ARGS__
#define SAME(x) x
#define PICK(x) pick(x, 1)
int pick(int x, int y) { return x + y; }
int area(int width, int height) { return width * height; }
int first() { return area(BOTH); }
int second() { return area(PICK(1), 3); }
int third() { return area(ALL(2, 3)); }
int fourth() { return area(SAME(SIZE)); }
