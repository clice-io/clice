#include "../../include/support/error.h"

int check(Error error) {
    return error_code(error) == 0 ? 0 : 1;
}
