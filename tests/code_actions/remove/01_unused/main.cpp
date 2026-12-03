int keep(int value);

/// Scales a value, a helper nothing calls any more.
int §(declaration)scale(int value, int factor);

int keep(int value) {
    return value + 1;
}

int scale(int value, int factor) {
    return value * factor;
}

int main() {
    return keep(1);
}
