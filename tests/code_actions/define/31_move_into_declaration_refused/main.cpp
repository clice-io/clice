// What the header's declarations would not compile with stays out of them:
// a body needing a class the header only declares, a function a friend
// declaration alone would declare, a parameter renamed that the
// declaration names again.

#include "widget.h"

namespace ns {
struct Impl {
    int value;
};

int Widget::§(sized)sized() const {
    return sizeof(Impl);
}

int §(befriended)befriended(Widget widget) {
    return widget.sized();
}

auto §(measure)measure(int y) -> decltype(y) {
    return y;
}
}
