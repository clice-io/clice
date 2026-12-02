// The initializer replaces a variable only where it computes the same
// value and reaches the same functions: not through a pointer a call may
// change, not where a temporary would call an overload for rvalues, not
// for a variable kept from one call to the next, a reference to a
// temporary, a use a jump runs again or an object destroyed elsewhere.

struct Node {
    int value;
};

void set(Node* node);

int stale(Node* node) {
    int §(through_pointer)v = node->value;
    set(node);
    return v;
}

struct Token {
    int get() const&;
    int get() const&&;
    int size() const;
};

Token make_token();
int measure(const Token& token);

int qualified() {
    Token §(ref_qualified)token = make_token();
    return token.get();
}

int member() {
    Token §(member)token = make_token();
    return token.size();
}

int argument() {
    Token §(argument)token = make_token();
    return measure(token);
}

int counted() {
    static int §(static_local)calls = 0;
    return calls;
}

struct Bits {
    unsigned flag : 3;
};

void inspect(const unsigned* flag);

void bit_reference(const Bits bits) {
    const unsigned& §(bit_reference)flag = bits.flag;
    inspect(&flag);
}

void use(int value);

void jumped_back(int a) {
    int §(jumped_back)next = a + 1;
again:
    use(next);
    a += 1;
    if(a < 10) {
        goto again;
    }
}

struct Logger {
    Logger() = default;
    ~Logger();
    int level() const;
};

int destroyed() {
    Logger §(destroyed)logger = Logger();
    int a = logger.level();
    int b = logger.level();
    return a + b;
}

struct Pair {
    int first;
};

Pair make_pair();
int choose(const int& value);
int choose(int&& value);

int field_overload() {
    Pair §(field_overload)pair = make_pair();
    return choose(pair.first);
}
