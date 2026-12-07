// Code the preprocessor skipped may use what the directive brings, which no
// scan sees: the directive stays.
namespace platform {
int handle = 0;
int fallback = 1;
}  // namespace platform

§(skipped)using namespace platform;

#ifdef PLATFORM_NATIVE
int native = handle;
#endif

int portable = fallback;
