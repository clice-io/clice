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
