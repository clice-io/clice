#pragma once

// What <cstddef> declares, which the case compiles without.
namespace std {
using size_t = decltype(sizeof(0));
}

struct Util {
    int value = 0;
};

#define TWICE(x) ((x) * 2)

#define DECLARE_TYPE(name) struct name##_type {}
DECLARE_TYPE(pasted);
