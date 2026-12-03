// A conditional and a comparison C++20 rewrites through `operator==` go
// under a parenthesized `!`.

struct Key {
    bool operator==(const Key&) const;
};

void yes();
void no();

void check(bool ready, int count, Key a, Key b) {
    §(conditional)if (ready ? count : 0) yes(); else no();
    §(rewritten)if (a != b) yes(); else no();
}
