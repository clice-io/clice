# C++20 modules

Symbols imported from a module need no header, while unused includes in a global module fragment are caught

A translation unit importing a C++20 module gets no missing-include warnings for imported declarations, while `#include` directives in a module unit's global module fragment are still checked.
