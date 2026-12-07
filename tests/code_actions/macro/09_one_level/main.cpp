void report(const char* message, const char* file, int line);

#define ASSERT(condition, message)                                                                 \
    do {                                                                                           \
        if(!(condition))                                                                           \
            report(message, __FILE__, __LINE__);                                                   \
    } while(0)
#define CHECK_POSITIVE(value) ASSERT((value) > 0, #value " must be positive")

void f(int count) {
    §(check)CHECK_POSITIVE(count);
}
