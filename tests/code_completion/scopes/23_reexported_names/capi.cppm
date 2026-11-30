module;
#include "capi.h"
export module capi;

extern "C" int c_function(int value) {
    return value;
}
