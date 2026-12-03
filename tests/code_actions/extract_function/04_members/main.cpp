class Counter {
public:
    void add(int amount) {
        §(in_class)⟦total += amount;
        calls += 1;⟧
    }

    int average() const;

private:
    int total = 0;
    int calls = 0;
};

int Counter::average() const {
    return §(out_of_line)⟦total / (calls + 1)⟧;
}
