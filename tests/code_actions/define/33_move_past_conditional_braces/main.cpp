#include "widget.h"

#ifdef DEBUG
void log() {}
#endif

namespace ui {
void Widget::draw() {}
}

int main() {
    ui::Widget widget;
    widget.draw();
    return widget.size();
}
