#include "widget.h"

namespace ns {
int Widget::§(id)id() const {
    return id_;
}

void Widget::§(resize)resize(int width, int h) {
    id_ = width * h;
}

template <class T>
void Widget::§(visit)visit(T& visitor) {
    visitor(id_);
}

int §(scale)scale(int value) {
    return value * 2;
}
}

static int offset() {
    return 1;
}

int ns::Widget::§(shifted)shifted() const {
    return id_ + offset();
}

int main() {
    ns::Widget widget;
    widget.resize(2, 3);
    return widget.id() + widget.shifted() + ns::scale(1);
}
