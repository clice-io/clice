struct Pair {
    int first;
    int second;
};

void f(Pair& pair, int index) {
    int values[4] = {};
    auto& §(slot)slot = values[index];
    slot = pair.first;
    slot += pair.second;
    const int& §(alias)first = pair.first;
    pair.second = first;
}
