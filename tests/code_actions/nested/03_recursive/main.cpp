// The definition calls itself, which a lambda cannot by its name: it only
// moves out.
namespace math {

int evaluate(int input) {
    int §(nested)fold(int value) {
        return value <= 1 ? 1 : value * fold(value - 1);
    }
    return fold(input);
}

}  // namespace math
