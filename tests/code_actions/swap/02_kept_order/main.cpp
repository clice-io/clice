// Swapping these would change what runs, or when.
struct Number {
    int value;
    bool operator<(const Number& other) const { return value < other.value; }
};

int next(int& counter) {
    return counter += 1;
}

bool use(int counter, int* pointer, Number a, Number b) {
    int both = next(counter) §(effects)+ next(counter);
    bool guarded = pointer §(guard)&& *pointer > 0;
    bool overloaded = a §(overloaded)< b;
    int difference = counter §(minus)- 1;
    return both + difference > 0 && guarded && overloaded;
}
