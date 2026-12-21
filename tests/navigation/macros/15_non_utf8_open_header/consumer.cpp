#include "legacy.h"

int use_sample() {
    return §(sample)SAMPLE_MACRO;
}

int use_trailing() {
    return §(trailing)TRAILING_COMMENT;
}

const char* use_greeting() {
    return §(greeting)GREETING;
}

int use_add() {
    return §(add)ADD(1, 2);
}

int use_branch() {
    return §(branch)BRANCH_MACRO;
}

int use_enum() {
    return §(flag_a)FLAG_A + §(flag_b)FLAG_B;
}

int use_anon() {
    return anon_obj.§(anon_field)anon_field;
}

void use_lam() {
    §(take_lam)take_lam(lam);
}

int use_func() {
    return §(func)legacy_func();
}
