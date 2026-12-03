int score(int value);

int total(const int* values, int count) {
    int sum = 0;
    §(loop)⟦for(int i = 0; i < count; i += 1) {
        sum += score(values[i]);
    }⟧
    return sum;
}
