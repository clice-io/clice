int g(int value);

int f(int x) {
    int a = §(undeclared)⟦missing(x) + 1⟧;
    int b = §(incomplete)⟦g(x) +⟧;
    return §(sound)⟦g(x) * 2⟧ + a + b;
}

int h(int x) {
    return §(unclosed)⟦g(x) * 2⟧ +
