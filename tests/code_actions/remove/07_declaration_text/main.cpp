// A declaration a comma joins to another stays, as does one a macro writes
// or one holding a directive; `extern "C"` without braces goes with the
// declaration it heads.
void §(shared)unused(), kept();

extern "C" void §(linkage)plain() {}

void use() {
    kept();
}

#define DECLARE(name) void name();

DECLARE(spelled)

void §(macro_declared)spelled() {}

void §(defines)configure() {
#define LIMIT 4
}

int limit_used = LIMIT;
