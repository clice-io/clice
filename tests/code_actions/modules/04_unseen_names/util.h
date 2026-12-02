#pragma once

struct Util {
    int value = 0;
};

#define TWICE(x) ((x) * 2)

#define DECLARE_TYPE(name) struct name##_type {}
DECLARE_TYPE(pasted);
