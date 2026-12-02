#include "put.h"
double stored = 0;
void put(int count, double value) { stored = count * value; }
void mark([[maybe_unused]] int const count, double value) { stored = value; }
