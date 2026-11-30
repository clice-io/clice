#pragma once

#ifdef API_MODULE
#define API_EXPORT export
#else
#define API_EXPORT
#endif

namespace api {
API_EXPORT int api_call(int);
}
