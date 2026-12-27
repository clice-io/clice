#include "dep.h"
#include "api.h"
#include "fragment.h"

int run() {
    Api a;
    return a.dep.v + make_fragment().v;
}
