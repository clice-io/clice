// The definition reads a local or a parameter of the function around it:
// only a lambda keeps reaching it.
int evaluate(int input) {
    int scale = 3;
    static int §(nested)combine(int value) noexcept {
        return value * scale;
    }
    return combine(input);
}

int shifted(int base) {
    int §(parameter)shift(int value) { return value + base; }
    return shift(1);
}
