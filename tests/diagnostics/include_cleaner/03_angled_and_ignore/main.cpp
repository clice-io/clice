#include <acme/wrap.h>
#include <acme/unused.h>
#include <ignored/skip.h>

int run() {
    Wrap w;
    Acme a;
    return w.v + a.v;
}
