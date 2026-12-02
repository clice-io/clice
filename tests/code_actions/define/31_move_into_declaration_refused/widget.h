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

struct Opaque;
void take(Opaque opaque);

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
