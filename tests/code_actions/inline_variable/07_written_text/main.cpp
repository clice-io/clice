// The initializer goes in as one operand: in parentheses unless it is a
// primary expression or the use takes it whole, a conversion to a class
// aside, and a macro's argument holding a comma. A declaration sharing its
// line goes with the blanks after it.

struct Box {
    Box(int value);
    int value;
};

Box operator*(Box a, Box b);

Box converted_operand(int a, int b) {
    int §(converted_operand)sum = a + b;
    return Box(2) * sum;
}

int size_of(int* p, int a) {
    auto §(size_of)n = sizeof a;
    return n[p];
}

#define ID(x) x

template <int A, int B>
int add() {
    return A + B;
}

int macro_argument() {
    int §(macro_argument)total = add<1, 2>();
    return ID(total);
}

int one_line(int a, int b) { int §(one_line)total = a + b; return total * 2; }
