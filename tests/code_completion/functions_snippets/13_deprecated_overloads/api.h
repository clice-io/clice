/// Deprecated equal_tie_b user-header overload.
[[deprecated]] void equal_tie_b(double);

/// Deprecated tri_b user-header overload.
[[deprecated]] int tri_b(int);

struct Widget {
    /// Deprecated dep_first overload.
    [[deprecated]] void dep_first(int);
    /// Active dep_first overload.
    void dep_first(double);

    /// Active active_first overload.
    void active_first(double);
    /// Deprecated active_first overload.
    [[deprecated]] void active_first(int);

    /// Deprecated all_dep int overload.
    [[deprecated]] void all_dep(int);
    /// Deprecated all_dep double overload.
    [[deprecated]] void all_dep(double);

    /// Deprecated static_mix_a instance overload.
    [[deprecated]] void static_mix_a(int);
    /// Active static_mix_a static overload.
    static void static_mix_a(double);

    /// Active static_mix_b static overload.
    static void static_mix_b(double);
    /// Deprecated static_mix_b instance overload.
    [[deprecated]] void static_mix_b(int);
};

struct InstA {
    /// Deprecated same_sig in InstA.
    [[deprecated]] void same_sig(int);
    /// Deprecated mixed in InstA.
    [[deprecated]] void mixed(int);
    /// Deprecated both_dep in InstA.
    [[deprecated]] void both_dep(int);

    /// Deprecated tri_bundle in InstA.
    [[deprecated]] int tri_bundle(int);
    /// Lower-ranked active tri_bundle in InstA.
    static void tri_bundle(char);

    /// Deprecated tri_same in InstA.
    [[deprecated]] int tri_same(int);
};

struct InstB {
    /// Active same_sig in InstB.
    void same_sig(int);
    /// Active mixed in InstB.
    void mixed(double);
    /// Deprecated both_dep in InstB.
    [[deprecated]] void both_dep(double);

    /// Equal-ranked active tri_bundle in InstB.
    static int tri_bundle(double);

    /// Lower-ranked active tri_same in InstB.
    static void tri_same(int);
};

struct InstC {
    /// Equal-ranked active tri_same in InstC.
    static int tri_same(int);
};
