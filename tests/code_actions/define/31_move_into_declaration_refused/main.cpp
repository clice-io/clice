// What the header's declarations would not compile with stays out of them:
// a body needing a class the header only declares, one calling a function
// the source file declares, and a function a friend declaration alone
// would declare.

#include "widget.h"

namespace ns {
struct Impl {
    int value;
};

static int helper() {
    return 1;
}

int Widget::§(sized)sized() const {
    return sizeof(Impl);
}

int Widget::§(helped)helped() const {
    return helper();
}

int §(befriended)befriended(Widget widget) {
    return widget.sized();
}
}
