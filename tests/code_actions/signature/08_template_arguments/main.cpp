template <class T, class U>
struct Pair {
    static constexpr int size = 2;
};

int area(int width, int height) { return width * height; }

int use(int a, int b, int c, int d) {
    return area(a < b, c > d) + area(Pair<int, int>::size, 1);
}
