// C has no references: code writing a variable of the enclosing function,
// or reading one a pointer may change, stays; the rest takes its variables
// by value.

int score(int value);

int total(const int* values, int count) {
    int sum = 0;
    for(int i = 0; i < count; i += 1) {
        §(written)⟦sum += score(values[i]);⟧
    }
    return sum + §(expression)⟦score(count) * 2⟧;
}

int* watched;

void reset(void) {
    *watched = 2;
}

int aliased(void) {
    int x = 1;
    watched = &x;
    §(aliased)⟦reset();
    return x;⟧
}

void release(int* handle);

int cleaned(void) {
    §(cleaned)⟦int handle __attribute__((cleanup(release))) = 1;⟧
    return score(0);
}

int literal_address(void) {
    const int* p = §(literal_address)⟦&(const int){7}⟧;
    return *p;
}
