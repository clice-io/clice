#ifndef HEADER_H
#define HEADER_H

struct Forward;

#include "cycle.h"

inline int §(read)read_context(HostContext ctx) {
    return ctx.value + cycle_offset();
}

#endif
