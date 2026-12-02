// A member the class's own names would find instead of what they find now
// is not added, nor one a delegating constructor could not initialize.
int count = 0;

struct Counter {
    Counter(int §(shadowing)count, int §(fresh)step) {}
    Counter(long §(delegating)start) : Counter(0, 1) {}

    int total() const {
        return count;
    }
};

struct Prefixed {
    Prefixed(int §(prefixed)value) {}

    int m_other = 0;
};
