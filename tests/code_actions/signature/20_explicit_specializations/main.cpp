// A specialization's parameters are the template's with its arguments in
// place, which the action does not write: the change is not made.

template <class T>
int area(int width, int height) { return width * height; }

template <>
int area<long>(int width, int height) { return width * height * 2; }

int use() { return area<int>(2, 3); }
