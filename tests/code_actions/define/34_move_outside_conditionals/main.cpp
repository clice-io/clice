#include "widget.h"

void Gauge::draw() {}

#include "late.h"

#if 1
void Gauge::extra() {}
#endif

int main() {
    Gauge gauge;
    gauge.draw();
    return gauge.level();
}
