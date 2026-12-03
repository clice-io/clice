int read_value();
int scale(int value);

void f() {
    int §(once)value = read_value();
    scale(value);
}

void g() {
    int §(twice)value = read_value();
    scale(value);
    scale(value);
}

void h(int x) {
    int §(later)value = read_value();
    scale(x);
    scale(value);
}
