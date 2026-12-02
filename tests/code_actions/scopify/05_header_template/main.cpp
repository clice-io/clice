// A template another file defines converts the value in its instantiation
// alone: the call site shows no conversion.
#include "util.h"

enum §(instantiated)Color { Red };

int next() {
    return increment(Red);
}
