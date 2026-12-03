// A C inline definition provides no external one: a function's body stays
// out of its header declaration, which would need `inline`.

#include "widget.h"

int §(area)area(int width, int height) {
    return width * height;
}
