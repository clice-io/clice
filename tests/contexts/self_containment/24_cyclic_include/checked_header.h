#ifndef CHECKED_HEADER_H
#define CHECKED_HEADER_H

#include "checked_cycle.h"

inline int §(checked)checked_value(HostContext ctx) {
    return ctx.value + checked_offset();
}

#endif
