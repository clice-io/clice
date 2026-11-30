module;
#include "box.h"
export module err;

export template <class T>
using Err = Box<T>;

auto seed = Err(0);
