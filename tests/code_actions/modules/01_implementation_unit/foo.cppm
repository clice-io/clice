export module foo;

export namespace foo {
int §(declared)declared(int x = 42);

int §(vetted)vetted();

int §(defined)defined(int x = 1) {
    return x + 1;
}

auto §(deduced)deduced() {
    return 42;
}

class Widget {
public:
    int §(method)method() const {
        return 1;
    }

private:
    struct §(impl)Impl;
    Impl* impl_ = nullptr;
};

struct Never;
void §(never)take_never(Never never);
}
