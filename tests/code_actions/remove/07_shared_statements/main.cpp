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

#define DECLARE(name) void name();

DECLARE(spelled)

void §(macro_declared)spelled() {}

template <bool B>
struct Flag {};

Flag<0 < 1> §(template_argument)kept_flag(), dropped_flag();

int limit = 1;
int compared = limit < 2, §(comparison)unused_after();

int read_compared() {
    return compared;
}

extern "C" {
int §(recursive_alias)countdown(int n) {
    return n ? countdown(n - 1) : 0;
}

int start(int) __attribute__((alias("countdown")));
}

[[gnu::retain]] void §(retained)kept_by_linker() {}

void §(defines)configure() {
#define LIMIT 4
}

int limit_used = LIMIT;
