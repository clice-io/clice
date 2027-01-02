#include "api.h"
#include <lib.h>

/// Deprecated equal_tie_a local overload.
[[deprecated]] void equal_tie_a(double);

void member_calls(Widget& w) {
    w.dep_f§(dep_first);
    w.active_f§(active_first);
    w.all_d§(all_dep);
    w.static_mix_a§(static_mix_a);
    w.static_mix_b§(static_mix_b);
    equal_tie_a§(equal_tie_a);
    equal_tie_b§(equal_tie_b);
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

void instantiate(InstA& a, InstB& b) {
    template_same(a);
    template_same(b);
    template_mixed(a);
    template_mixed(b);
    template_both_dep(a);
    template_both_dep(b);
}
