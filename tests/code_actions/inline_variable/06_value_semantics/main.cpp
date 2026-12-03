// A copy only read is replaced by its initializer, a class value too: as
// the object of a member call, an argument or the value returned.

struct Token {
    int size() const;
};

Token make_token();
int measure(const Token& token);

int member() {
    Token §(member)token = make_token();
    return token.size();
}

int argument() {
    Token §(argument)token = make_token();
    return measure(token);
}

int returned(int a) {
    int §(returned)next = a + 1;
    return next;
}
