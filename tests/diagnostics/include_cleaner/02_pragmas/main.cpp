#include "kept_inline.h" // IWYU pragma: keep
// IWYU pragma: begin_keep
#include "kept_block.h"
// IWYU pragma: end_keep
#include "always_kept.h"
#include "public_api.h"
#include "exporter.h"
#include "macros.h"
#include "unused.h"
#ifdef PREAMBLE_SWITCH
#define ENABLED 1
#endif

int use() {
    DetailType d;
    Exported e;
    return d.v + e.v;
}
