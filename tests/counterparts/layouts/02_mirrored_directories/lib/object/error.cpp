#include "../../include/object/internal.h"

Error object_error(int code) {
    return Error{code};
}
