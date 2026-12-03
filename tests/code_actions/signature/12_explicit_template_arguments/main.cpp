// The arguments of a call follow its template arguments, the last closed
// by the `>>` another one shares.

template <class T>
struct Box {};

template <class T>
int area(int width, int height) { return width * height; }

int use() { return area<Box<Box<int>>>(2, 3) + area<int>(4, 5); }
