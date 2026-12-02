// The definition reads a local of the function around it: only a lambda
// keeps reaching it.
int evaluate(int input) {
    int scale = 3;
    static int §(nested)combine(int value) noexcept {
        return value * scale;
    }
    return combine(input);
}
