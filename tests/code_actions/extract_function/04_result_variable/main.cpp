int weight(int item);

int heaviest(const int* items, int count) {
    §(search)⟦int best = 0;
    for(int i = 0; i < count; i += 1) {
        if(weight(items[i]) > best) {
            best = weight(items[i]);
        }
    }⟧
    return best;
}
