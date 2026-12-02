#include "widget.h"

namespace ns {
int helper(long) {
    return 1;
}

static int helper(int) {
    return 2;
}
}

int main() {
    ns::Widget widget(1);
    return widget.calls() + widget.guarded() + widget.commented() + befriended(widget) +
           ns::redeclared() + ns::scaled() + ns::early();
}
