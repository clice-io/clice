#define PACKED [[gnu::packed]]
#define ATTR(x) [[x]]
#define SCOPED(ns, name) [[ns::name]]
#define GNU_ATTR(x) __attribute__((x))
#define DECLSPEC_ATTR(x) __declspec(x)

#if 0
#define __declspec(x)
#endif

struct __attribute__((capability("mutex"))) Mutex {};

struct AlignedType {
    int a;
};

void cleanup_int(int* p);

constexpr int kLimit = 8;

struct [[gnu /* c */ :: packed]] CommentScoped {};
[[using /* c */ gnu /* c */ : /* c */ hot, noinline]] void commented_using();

[[gnu::const]] int pure_std();
__attribute__((const)) int pure_gnu();

struct __declspec(align(16)) DeclSpecAligned {
    int v;
};

__declspec(noinline) void declspec_fn();

struct Guarded {
    Mutex mu;
    int value __attribute__((guarded_by(mu))) = 0;
    int* [[clang::annotate_type("tag", kLimit)]] tagged;
};

__attribute__((format(printf, 1, 2))) void logf(const char* fmt, ...);

void checked(int x) __attribute__((diagnose_if(x == 0, "zero", "warning")));

template <typename T>
struct alignas(AlignedType) alignas(sizeof(T)) Padded {
    T item;
};

void run(int x) {
    [[assume(x > 0)]];
    int local __attribute__((cleanup(cleanup_int))) = x;
    (void)local;
}
