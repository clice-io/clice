#include "widget.h"

namespace ui {
struct Widget::Impl {
    void run() {}
};

void Widget::draw() {}
}

int main() {
    ui::Widget widget;
    widget.draw();
    widget.make();
    return widget.size();
}
