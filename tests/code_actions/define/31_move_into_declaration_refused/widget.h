#pragma once

namespace ns {
struct Impl;

struct Widget {
    int sized() const;
    friend int befriended(Widget widget);
};

auto measure(int x) -> decltype(x);

struct Outer {
    struct Inner;
    static Inner inners[1];
    int inner_size() const;
    int inners_size() const;
};

template <class T>
struct Owner {
    ~Owner() {
        static_assert(sizeof(T) > 0);
        delete pointer;
    }

    T* pointer = nullptr;
};

struct Pimpl {
    struct Impl;
    ~Pimpl();
    Owner<Impl> impl;
};

template <class... Ts>
struct Many {
    ~Many() {
        static_assert((sizeof(Ts) + ...) > 0);
    }
};

struct Packed {
    struct Impl;
    ~Packed();
    Many<Impl> impls;
};

struct Detail;

struct Based : Owner<Detail> {
    ~Based();
};

struct Node;
Node* next(Node* node);

struct Opaque;
void take(Opaque opaque);
using OpaqueAlias = Opaque;
using OpaqueRef = Opaque&;
unsigned measured_ref();
void catches();

struct Source;

struct Interface {
    virtual ~Interface() {}
};

Interface* cast_source(Source* source);

template <class T>
int defaulted();

inline int counter = 1;
#define READ_COUNTER (counter)
int read_count(int counter);

constexpr int width = 4;
#define DEFAULT_WIDTH width
int widened(int old, int extra = DEFAULT_WIDTH);

int defaulting(int);
int calls_default();

int answered();

void bumped(const int count);

[[deprecated("old")]] void retired();

static const int fixed = 42;
const int* address();

static int counter_state;
int next_count();

struct Item;
void fail_with(Item* item);

#define MAKE_LOCAL                                                                                 \
    int shadow = 42;                                                                               \
    return shadow;
int shadowing(int shadow);

constexpr int stored = 2;
#define ALIASED stored
#define stored 1
int aliased();
#undef stored

constexpr int fallback = 1;
int pad(int, int n = fallback);

void started();

constexpr int limit = 1;
int bounded(int limit);

constexpr int factor = 2;
#define factor 1
int scaled_by();
#undef factor
}

namespace extra {
constexpr int bonus = 3;
}

namespace ns {
int with_bonus();
using namespace extra;
}
