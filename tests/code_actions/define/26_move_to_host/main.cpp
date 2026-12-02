#include "widget.h"

namespace ns {
int area(const Widget& widget) {
    return widget.id() * widget.id();
}
}

int main() {
    ns::Widget widget(1);
    widget.resize(2);
    return widget.twice() + ns::scale(1);
}
