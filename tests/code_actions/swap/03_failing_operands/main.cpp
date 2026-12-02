// An operand that can overflow keeps its guard first; one of a class type may
// make the swapped operator call another function; a moved operator call
// keeps its grouping.
struct Celsius {
    constexpr operator int() const {
        return 0;
    }
};

constexpr bool operator>(int, Celsius) {
    return false;
}

struct Sum {
    int operator+(int) const {
        return 0;
    }
};

struct Flag {
    constexpr bool operator==(bool) const {
        return true;
    }
};

template <bool B>
struct Box {};

bool use(int x, Celsius c, Sum s, int b, int d) {
    bool guarded = x < 2147483647 §(overflow)&& x + 1 > 0;
    bool converted = c §(converted)< 1;
    int grouped = s + b §(grouped)+ d;
    Box<Flag{} == 1 §(argument)< 2> box;
    return guarded && converted && grouped > 0;
}

bool flagged(bool ready) {
    int value;
    if(ready) {
        value = 1;
    }
    return ready §(uninitialized)&& value;
}

bool referenced(bool ready) {
    int value;
    if(ready) {
        value = 1;
    }
    int& alias = value;
    return ready §(reference)&& alias;
}

struct Reading {
    bool valid = false;
    int value;
};

bool usable(const Reading& reading) {
    return reading.valid §(member_guard)&& reading.value;
}

bool through(bool ready, const int& value) {
    return ready §(reference_parameter)&& value;
}

int pasted(int a, int b) {
    return +a §(pasted)+b;
}

int unary(int x, int a, int b) {
    return x-a §(minus_operand)*-b;
}

bool before(const int* p, const int* end) {
    return p §(pointer_order)&& p < end;
}

int keyword(int a, int b) {
    return(a)§(after_keyword)+b;
}

int exponent(int a) {
    return a§(hex_exponent)+0xe;
}
