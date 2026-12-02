// The attributes leading a definition no declaration matches lead the
// declaration offered: `[[noreturn]]` must be on the first one.

struct Local {
    int value = 0;
};

[[noreturn]] void Local::§(fails)fails() {
    __builtin_trap();
}
