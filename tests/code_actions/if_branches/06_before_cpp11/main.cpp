// Before C++11, `<::` reads as the digraph `<:` and a `:`: the opposite of
// `>=` keeps apart from the `::` after it.

int limit = 1;
void yes();
void no();

void check(int value) {
    §(digraph)if (value>=::limit) yes(); else no();
}
