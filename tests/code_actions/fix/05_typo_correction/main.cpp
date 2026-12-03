// The compiler's typo correction is a quick fix like any other, each one
// the user's call: no action applies the two at once.

int sum(int count) {
    int total = 0;
    total += §(typo)totl + count;
    total += totl;
    return total;
}
