// The variable goes before the statement, where what the expression names
// must already be declared and nothing may jump past it.

int g(int value);

int f(int x) {
    int a = g(x), b = §(sibling)⟦a + 1⟧;
    if(int k = g(x); §(condition)⟦k * 2⟧ > b) {
        return k;
    }
    switch(x) {
        case 1: b = §(case_body)⟦g(b)⟧; break;
        default: break;
    }
    if(b > 0) {
        goto done;
    }
    b = §(before_label)⟦g(a)⟧;
done:
    return b;
}
