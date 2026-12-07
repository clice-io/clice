#include "lib/api.h"
#include "lib/detail/alone.h"
#include "lib/umbrella.h"

int use = lib::impl_value() + lib::exported_value() + lib::alone_value();
