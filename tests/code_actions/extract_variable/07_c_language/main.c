// C has no `auto` and no references: the variable is declared with the
// type spelled out, and holds a copy of what is only read.

struct point {
    int x;
    int y;
};

int norm(struct point p);

int f(struct point* p, int scale) {
    int a = norm(*p) + §(product)⟦scale * 2⟧;
    int b = §(member)⟦p->x⟧ + 1;
    §(written)⟦p->y⟧ = a + b;
    return a + b;
}
