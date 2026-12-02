// A conditional and a comparison C++20 rewrites through `operator==` go
// under a parenthesized `!`; the opposite of `<` keeps apart from a `>`
// before it, which would make `>>=`; an overloaded assignment, also before a
// comma, keeps the parentheses that keep it from reading as a declaration.

template <class T>
constexpr int bound = 1;

struct Key {
    bool operator==(const Key&) const;
};

struct Slot {
    Slot(int);
    bool operator=(int);
};

void yes();
void no();

void check(bool ready, int count, Key a, Key b) {
    §(conditional)if (ready ? count : 0) yes(); else no();
    §(rewritten)if (a != b) yes(); else no();
    §(template_close)if (bound<int><count) yes(); else no();
    §(assigned)if (!(Slot(count) = 2)) yes(); else no();
    §(comma)if (!(Slot(count) = 2, ready)) yes(); else no();
}
