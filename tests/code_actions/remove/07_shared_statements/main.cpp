// A declaration sharing its statement with another stays; `extern "C"`
// without braces goes with the declaration it heads.
void kept(), §(shared)unused();

extern "C" void §(linkage)plain() {}

void use() {
    kept();
}
