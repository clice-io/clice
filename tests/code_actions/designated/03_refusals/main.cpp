// A base no designator names, an element of a member's own list whose
// braces are elided, and a union initialize nothing a designator can say.
struct Base {
    int id;
};

struct Derived : Base {
    int value;
};

struct Pair {
    int items[2];
    int count;
};

union Number {
    int integer;
    float real;
};

Derived derived§(base){{1}, 2};
Pair pair§(elided){1, 2, 3};
Number number§(union){1};
