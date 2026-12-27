struct Target {
    int count;
    int value;
    void set(int x);
    void reset();
    void overloaded();
    void overloaded(int x);
    static int shared;
};

struct OtherTarget {
    void overloaded();
    void overloaded(double y);
};

struct Smart {
    Target* operator->() const;
    Target* get() const;
    void reset();
    static int tag;
};

void cases(Target* target, Smart smart) {
    target.§(empty);
    target.va§(prefix);
    target.v§(mid_word)alue;
    target.se§(snippet);
    target.ov§(overloaded);
    target. §(spaced);
    target.
        §(multiline);
    smart.§(mixed_all);
    smart.re§(mixed_same_name);
    int picked = smart.§(expected_type);
    (void)picked;
}

template <class T>
void templated(T ptr) {
    ptr.ov§(template_overloaded);
}

void instantiate(Target* a, OtherTarget* b) {
    templated(a);
    templated(b);
}
