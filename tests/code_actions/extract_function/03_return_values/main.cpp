struct Items {
    unsigned long count() const;
};

auto measure(const Items& items, bool empty_ok) {
    §(tail)⟦if(empty_ok) {
        return items.count();
    }
    return items.count() + 1;⟧
}

int classify(int x) {
    §(branches)⟦if(x < 0) {
        return -1;
    } else {
        return 1;
    }⟧
}
