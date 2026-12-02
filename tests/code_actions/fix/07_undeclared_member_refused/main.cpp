// The return type of a definition no declaration matches is never deduced:
// a declaration could only spell `auto`, which other files cannot call. A
// type found through a using-directive after the class, or declared after
// it, is not seen in the class: no declaration is offered for either, nor
// for one naming a parameter as a macro the class sees is named, nor for a
// default argument converting a class the class sees incomplete, nor for a
// return type whose `decltype` the class would read otherwise.

#include "widget.h"

auto Widget::§(deduced)deduced() {
    return id_;
}

namespace other {
struct Token {};
}

using namespace other;

void Widget::§(after_using)after_using(Token) {}

struct Later {};

void Widget::§(names_later)names_later(Later) {}

void Widget::§(macro_named)macro_named(int level) {}

struct Derived : Base {};

void Widget::§(converts)converts(Base& base = get_derived()) {}

decltype(make_value()) Widget::§(made)made() {
    return 0;
}
