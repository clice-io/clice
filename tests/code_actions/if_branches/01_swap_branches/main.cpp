int load();
void save(int value);
void reset();

void sync(bool dirty) {
    §(blocks)if (dirty) {
        // write back first
        save(load());
    } else {
        reset();
    }
    if (§(condition)dirty) save(1); §(statements)else reset();
}
