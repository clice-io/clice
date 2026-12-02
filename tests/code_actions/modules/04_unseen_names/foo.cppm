module;
#include "util.h"
export module foo;

struct Local {};

export int §(uses_header)uses_header(Util util) {
    return TWICE(util.value);
}

export int §(uses_purview)uses_purview(Local) {
    return 1;
}
