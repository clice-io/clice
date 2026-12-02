// A variable is computed before its statement, once: an expression the
// statement evaluates conditionally, repeatedly or not at all stays, and
// so does one evaluated after something it could interfere with.

int next();
int g(int value);

struct Node {
    Node* link;
    int value;
};

int f(Node* node, int limit) {
    int total = 0;
    if(node && §(guarded)⟦node->value * 2⟧ > 0) {
        total += 1;
    }
    total += limit > 0 ? §(branch)⟦g(limit)⟧ : 0;
    while(total < §(condition)⟦g(total)⟧) {
        total += 1;
    }
    for(int i = 0; i < limit; i += 1) {
        total += §(body)⟦g(i)⟧;
    }
    total += sizeof(§(unevaluated)⟦next()⟧);
    total = (next(), §(sequenced)⟦next() + 1⟧);
    total = (total += 1, §(written)⟦total * 2⟧);
    return §(first)⟦g(total)⟧ + next();
}
