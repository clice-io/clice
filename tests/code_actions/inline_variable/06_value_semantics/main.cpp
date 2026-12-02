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

struct Cache {
    mutable int hits = 0;
};

void probe(const Cache& cache);

int mutable_through_const() {
    const Cache cache{};
    int §(mutable_through_const)seen = cache.hits + 1;
    probe(cache);
    return seen;
}

struct Text {};

struct View {
    View(const Text& text);
    View(Text&& text) = delete;
};

Text make_text();

void converted() {
    Text §(converted)text = make_text();
    View view(text);
}

struct Sizes {
    int size();
    int size() const;
};

Sizes make_sizes();

int const_variable() {
    const Sizes §(const_variable)sizes = make_sizes();
    return sizes.size();
}

struct Guard {
    Guard();
    ~Guard();
    int id() const;
};

Guard make_guard();
void work();

void guarded() {
    Guard §(guarded)guard = make_guard();
    if(guard.id() > 0) {
        work();
    }
}

int returned(int a) {
    int §(returned)next = a + 1;
    return next;
}

void release(int* handle);

int cleaned() {
    int §(cleaned)handle __attribute__((cleanup(release))) = 1;
    return handle;
}

int aliased_copy() {
    int x = 1;
    int §(aliased_copy)snapshot = x;
    const int& kept = snapshot;
    x = 2;
    return kept;
}

constexpr bool evaluated() {
    return __builtin_is_constant_evaluated();
}

bool constant_initializer() {
    constexpr bool §(constant_initializer)early = evaluated();
    return early;
}

bool const_initializer() {
    const bool §(const_initializer)early = evaluated();
    return early;
}

struct Holder {
    int n;
    const int* ptr() const;
};

Holder make_holder();

int pointer_into() {
    Holder §(pointer_into)holder = make_holder();
    const int* p = holder.ptr();
    return *p;
}
