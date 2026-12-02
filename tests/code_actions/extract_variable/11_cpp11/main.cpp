// A C++11 constexpr function's body is its `return` alone: no variable
// goes there. Any other function takes one.

constexpr int next(int n) {
    return (§(constexpr_body)⟦n + 1⟧) * 2;
}

int later(int n) {
    return (§(plain_body)⟦n + 1⟧) * 2;
}
