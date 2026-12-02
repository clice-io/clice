#include "area.h"
int extra = 1;
#define EXTRA extra
int area(int width, int height) { return width * height + EXTRA; }
