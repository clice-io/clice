// A bit-field, which no reference binds, is copied where only read; a
// comma expression keeps its parentheses; a member function named without
// its call is no value.

struct Flags {
    unsigned ready : 1;
    unsigned count : 3;
};

int bits(Flags& flags) {
    int total = §(read_bits)⟦flags.count⟧ + 1;
    §(written_bits)⟦flags.ready⟧ = 1;
    return total;
}

int comma(int a, int b) {
    return (§(comma)⟦a + 1, b + 2⟧) * 3;
}

struct Stepper {
    int step(int by);
};

int bound_member(Stepper& stepper) {
    return §(bound_member)⟦stepper.step⟧(1);
}
