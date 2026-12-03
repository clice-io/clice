// The initializer goes in as one operand: in parentheses unless it is a
// primary expression or the use takes it whole, a conversion to a class
// aside. A name it spells, a macro's expansion included, must find the
// same declaration where it goes.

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

#define NEXT (a + 1)

int macro_shadowed(int a) {
    int §(macro_shadowed)next = NEXT;
    {
        int a = 100;
        return next + a;
    }
}

#define LIMIT 1

int redefined() {
    int §(redefined)limit = LIMIT;
#undef LIMIT
#define LIMIT 2
    return limit;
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

int later_macro() {
    int value = 1;
    int §(later_macro)copy = value;
#define value 99
    return copy;
#undef value
}

int hex_operand() {
    int §(hex_operand)mask = 0xfe;
    return mask+1;
}

constexpr int level = 1;

namespace other {
constexpr int level = 2;
}

int directive_between() {
    int §(directive_between)saved = level;
    using namespace other;
    return saved;
}
