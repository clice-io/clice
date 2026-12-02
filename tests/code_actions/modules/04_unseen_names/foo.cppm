module;
#include "util.h"
export module foo;

struct Local {};

static int internal() {
    return 2;
}

export int §(uses_internal)uses_internal() {
    return internal();
}

#define LOCAL(x) (x)

export int §(uses_local_macro)uses_local_macro() {
    return LOCAL(1);
}

export int §(uses_header)uses_header(Util util) {
    return TWICE(util.value);
}

export int §(uses_purview)uses_purview(Local) {
    return 1;
}

namespace {
enum { fallback = 42 };
}

export int §(uses_unnamed)uses_unnamed() {
    return fallback;
}

export void pick(double);

export int §(picks)picks() {
    pick(1);
    return 0;
}

export void pick(int);

export auto §(measured)measured() {
    return sizeof(int);
}
