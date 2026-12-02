// The variable goes before the statement, where what the expression names
// must already be declared and nothing may jump past it: a label or a
// `case` after it.

int g(int value);

int sibling(int x) {
    int a = g(x), b = (§(sibling)⟦a + 1⟧) * 2;
    return b;
}

int condition(int x) {
    if(int k = g(x); §(condition)⟦k * 2⟧ > 0) {
        return k;
    }
    return 0;
}

int cases(int x) {
    int b = 0;
    switch(x) {
        case 1:
            b = 1;
            b = §(case_body)⟦g(b)⟧;
            break;
        default: break;
    }
    return b;
}

int labels(int x) {
    int b = g(x);
    if(b > 0) {
        goto done;
    }
    b = §(before_label)⟦g(b + 1)⟧;
done:
    return b;
}

int nested_case(int x) {
    int r = 0;
    switch(x) {
        case 0: {
            r = (§(nested_case)⟦x + 1⟧) * 2;
            case 1:
                return r;
        }
    }
    return 0;
}

int after_last_case(int x) {
    int b = 0;
    switch(x) {
        case 1: b = 1; break;
        default:
            b = 2;
            b = §(after_last_case)⟦g(b)⟧;
    }
    return b;
}

int first_occurrence(int x) {
    int y = 1, z = (x + y) * 2;
    int w = (§(first_occurrence)⟦x + y⟧) * 3;
    return z + w;
}

int local_type() {
    if(struct Local { int x; } local{}; §(local_type)⟦sizeof(Local)⟧ > 0) {
        return local.x;
    }
    return 0;
}
