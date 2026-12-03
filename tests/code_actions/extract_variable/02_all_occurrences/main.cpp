int scale(int value);

int f(int x, int y) {
    int a = (§(repeated)⟦x + y⟧) * 2;
    int b = scale(x + y);
    if(a > b) {
        return x + y;
    }
    return a + b;
}

int g(int x, int y) {
    int a = (§(changed)⟦x + y⟧) * 3;
    x += 1;
    return a + (x + y);
}
