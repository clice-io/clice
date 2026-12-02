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
    int inner_size() const;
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
}
