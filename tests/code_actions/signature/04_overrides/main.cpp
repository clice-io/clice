#include "shape.h"
double total(const Shape& shape, const Square& square) {
    return shape.area(1.0) + square.area(2.0);
}
