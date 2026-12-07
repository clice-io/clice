#include "shapes.h"
#define LIMIT limit
int area(int width, int height) { return width * height; }
int scaled(int value, int factor) { return value * 2; }
int capped(int value, int limit) { return value < LIMIT ? value : LIMIT; }
