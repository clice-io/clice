#include <acme/wrap.h>
#include <acme/unused.h>

int gen() {
    Wrap w;
    Acme a;
    return w.v + a.v;
}
