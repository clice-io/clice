#include "widget.h"

namespace ui {
struct Widget::Impl {
    void run() {}
};

void Widget::draw() {}

Widget::~Widget() = default;

struct Part {};

template <class T>
struct Slot {
    T value;
};
}

int main() {
    ui::Widget widget;
    widget.draw();
    widget.make();
    return widget.size() + widget.padded();
}
