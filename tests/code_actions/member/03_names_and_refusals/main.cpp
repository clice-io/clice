// A name the class declares already is not taken again, and a delegating
// constructor initializes no member.
struct Counter {
    Counter(int §(taken)total, int §(fresh)step) {}
    Counter(long §(delegating)start) : Counter(0, 1) {}

    int total() const {
        return 0;
    }
};

struct Prefixed {
    Prefixed(int §(prefixed)value) {}

    int m_other = 0;
};
