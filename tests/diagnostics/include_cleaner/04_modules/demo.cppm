module;
#include "used_gmf.h"
#include "unused_gmf.h"
export module demo;

export struct Widget {
    int v = used_helper();
};
