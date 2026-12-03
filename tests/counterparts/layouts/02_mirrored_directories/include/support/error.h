#pragma once

#include "compiler.h"

struct Error {
    int code;
};

int error_code(Error error);
