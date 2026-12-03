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

void Widget::§(draw)draw() {
    id_ = 1;
}

template <class T>
T Box<T>::§(get)get() const {
    return value;
}

template <class U>
U Box<U>::§(peek)peek() const {
    return value;
}

int §(scale)scale(int value) {
    return value * 2;
}

inline int §(doubled)doubled(int v) {
    return v * 2;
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
    return widget.id() + widget.shifted() + ns::scale(1) + ns::doubled(1) +
           ns::Box<int>().get();
}
