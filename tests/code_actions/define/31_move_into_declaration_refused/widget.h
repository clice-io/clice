#pragma once

namespace ns {
struct Impl;

struct Widget {
    int sized() const;
    friend int befriended(Widget widget);
};

auto measure(int x) -> decltype(x);
}
