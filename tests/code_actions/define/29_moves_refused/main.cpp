#include "widget.h"

int main() {
    ns::Widget widget(1);
    return widget.guarded() + widget.commented() + befriended(widget) + ns::redeclared() +
           ns::scaled() + ns::early();
}
