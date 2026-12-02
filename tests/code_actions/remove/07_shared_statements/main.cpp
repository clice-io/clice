// A declaration sharing its statement with another stays; `extern "C"`
// without braces goes with the declaration it heads.
void kept(), §(shared)unused();

extern "C" void §(linkage)plain() {}

void use() {
    kept();
}

extern "C" {
int §(aliased)original() {
    return 1;
}
int copy() __attribute__((alias("original")));
}

int call() {
    return copy();
}

int bounded[1 < 2], §(bound)spare();

int first() {
    return bounded[0];
}
