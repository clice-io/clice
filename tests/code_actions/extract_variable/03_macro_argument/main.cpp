struct Point {
    int x();
    int y();
};

#define ADD(a, b) a + b
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define SQUARE(x) ((x) * (x))
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if(!(condition))                                                                           \
            fail(#condition);                                                                      \
    } while(0)

void fail(const char* message);

int f(Point p) {
    int sum = ADD(§(argument)⟦p.x()⟧, p.y());
    int most = MAX(§(twice)⟦p.x()⟧, 0);
    CHECK(§(stringized)⟦p.y()⟧ > 0);
    int area = §(expansion)⟦SQUARE(sum)⟧ + 1;
    return §(partial)⟦ADD(sum, most)⟧ * 2 + area;
}
