#include "../../include/object/error.h"

int run(int code) {
    return error_code(object_error(code));
}
