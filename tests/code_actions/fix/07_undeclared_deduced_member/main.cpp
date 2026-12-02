// The return type of a definition no declaration matches is never deduced:
// a declaration could only spell `auto`, which other files cannot call.

#include "widget.h"

auto Widget::§(deduced)deduced() {
    return id_;
}
