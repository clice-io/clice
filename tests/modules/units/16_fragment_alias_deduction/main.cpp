// err.cppm's Err(0) makes clang build the deduction guide of Err in the
// module; deducing through Err here, where box.h is included too, built a
// second one and found the two ambiguous (llvm/llvm-project#245967).
#include "box.h"
import err;

auto §(result)result = Err(42);
