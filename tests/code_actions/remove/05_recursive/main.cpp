int §(recursive)factorial(int n) {
    return n <= 1 ? 1 : n * factorial(n - 1);
}

int main() {
    return 0;
}

// A call from the function's own body is no use.
