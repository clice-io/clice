#include "widget.h"

namespace ui {
void Widget::draw() {}

Widget::~Widget() = default;

struct Widget::Impl {
    void run() {}
};
}

int main() {
    ui::Widget widget;
    widget.draw();
    widget.make();
    return widget.size() + widget.padded();
}
