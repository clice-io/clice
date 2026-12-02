// C has no references: code writing a variable of the enclosing function
// stays, and the rest takes its variables by value.

int score(int value);

int total(const int* values, int count) {
    int sum = 0;
    for(int i = 0; i < count; i += 1) {
        §(written)⟦sum += score(values[i]);⟧
    }
    return sum + §(expression)⟦score(count) * 2⟧;
}
