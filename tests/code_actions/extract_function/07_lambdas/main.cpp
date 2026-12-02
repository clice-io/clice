// Code in a lambda moves before the function holding the lambda; what it
// reads of the lambda and of the function become parameters, those the
// lambda shares by reference passed by reference to const. A lambda in the
// code capturing what the code declares takes nothing from outside.

int g(int value);

int f(int base) {
    int offset = 2;
    auto apply = [&](int x) {
        return §(body)⟦g(x + base) * offset⟧;
    };
    return apply(1);
}

void use(int value);

int loop(int n) {
    §(loop_capture)⟦for(int i = 0; i < n; i += 1) {
        auto read = [&] { return i; };
        use(read());
    }⟧
    return n;
}
