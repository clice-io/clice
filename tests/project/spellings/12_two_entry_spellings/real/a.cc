#include "macros.h"
#include "../common.h"

#if WHICH == 1
int active_variant() { return 1; }
#elif WHICH == 2
int active_variant() { return 2; }
#endif

constexpr int pick = WHICH;
