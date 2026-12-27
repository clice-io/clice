struct HostCtx {
    int v;
};
#include "pub.h"
int call_pub() {
    return from_pub(HostCtx{1});
}
