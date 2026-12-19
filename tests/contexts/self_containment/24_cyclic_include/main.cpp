struct HostContext {
    int value;
};

#include "header.h"
#include "checked_header.h"

int main() {
    return read_context(HostContext{42}) + checked_value(HostContext{10});
}
