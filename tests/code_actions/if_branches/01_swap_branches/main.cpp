int load();
void save(int value);
void reset();

void sync(bool dirty) {
    §(blocks)if (dirty) {
        save(load());
    } else {
        reset();
    }
    if (dirty) save(1); §(statements)else reset();
}
