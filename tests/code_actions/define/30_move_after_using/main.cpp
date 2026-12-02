// A using-directive before the definition may be what its body's names are
// found through, which the header does not see: the body stays.

#include "widget.h"

using namespace ns;

int Widget::§(id)id() const {
    return id_;
}
