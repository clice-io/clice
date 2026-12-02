struct Name {
    bool operator==(const Name&) const;
};

void yes();
void no();

void check(int count, double ratio, int* slot, bool ready, Name a, Name b) {
    §(equal)if (count == 0) yes(); else no();
    §(less)if (count < 10) yes(); else no();
    §(floating)if (ratio < 0.5) yes(); else no();
    §(floating_equal)if (ratio == 0.5) yes(); else no();
    §(pointer)if (slot == nullptr) yes(); else no();
    §(negated)if (!ready) yes(); else no();
    §(negated_group)if (!(count == 0 || ready)) yes(); else no();
    §(logical)if (ready && slot) yes(); else no();
    §(call)if (slot[0]) yes(); else no();
    §(assignment)if (!(count = *slot)) yes(); else no();
    §(overloaded)if (a == b) yes(); else no();
}
