int g(int value);

int f(int x) {
    §(undeclared)⟦int a = missing(x);
    g(a);⟧
    §(sound)⟦g(x);⟧
    return x +;
}

void h(int x) {
    §(unclosed)⟦if(x) {
        g(x);⟧
