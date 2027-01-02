#include "api.h"
#include <lib.h>

/// Deprecated equal_tie_a local overload.
[[deprecated]] void equal_tie_a(double);

/// Deprecated tri_a local overload.
[[deprecated]] int tri_a(int);

void member_calls(Widget& w) {
    w.dep_f§(dep_first);
    w.active_f§(active_first);
    w.all_d§(all_dep);
    w.static_mix_a§(static_mix_a);
    w.static_mix_b§(static_mix_b);
    equal_tie_a§(equal_tie_a);
    equal_tie_b§(equal_tie_b);
    int r1 = tri_a§(tri_a);
    int r2 = tri_b§(tri_b);
}

template <typename T>
void template_same(T& t) {
    t.same_s§(inst_same);
}

template <typename T>
void template_mixed(T& t) {
    t.mix§(inst_mixed);
}

template <typename T>
void template_both_dep(T& t) {
    t.both_d§(inst_both_dep);
}

template <typename T>
void template_tri_bundle_ab(T& t) {
    int r = t.tri_b§(inst_tri_bundle_ab);
}

template <typename T>
void template_tri_bundle_ba(T& t) {
    int r = t.tri_b§(inst_tri_bundle_ba);
}

template <typename T>
void template_tri_same_abc(T& t) {
    int r = t.tri_s§(inst_tri_same_abc);
}

template <typename T>
void template_tri_same_cba(T& t) {
    int r = t.tri_s§(inst_tri_same_cba);
}

void instantiate(InstA& a, InstB& b, InstC& c) {
    template_same(a);
    template_same(b);
    template_mixed(a);
    template_mixed(b);
    template_both_dep(a);
    template_both_dep(b);
    template_tri_bundle_ab(a);
    template_tri_bundle_ab(b);
    template_tri_bundle_ba(b);
    template_tri_bundle_ba(a);
    template_tri_same_abc(a);
    template_tri_same_abc(b);
    template_tri_same_abc(c);
    template_tri_same_cba(c);
    template_tri_same_cba(b);
    template_tri_same_cba(a);
}
