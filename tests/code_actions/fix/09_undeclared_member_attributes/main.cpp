// The attributes leading a definition no declaration matches lead the
// declaration offered: `[[noreturn]]` must be on the first one. The comment
// after them stays with the definition.

struct Local {
    int value = 0;
};

[[noreturn]] // always aborts
void Local::§(fails)fails() {
    __builtin_trap();
}
