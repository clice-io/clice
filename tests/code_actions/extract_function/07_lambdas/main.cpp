// Code in a lambda moves before the function holding the lambda; what it
// reads of the lambda and of the function become parameters, those the
// lambda shares by reference passed by reference to const.

int g(int value);

int f(int base) {
    int offset = 2;
    auto apply = [&](int x) {
        return §(body)⟦g(x + base) * offset⟧;
    };
    return apply(1);
}
