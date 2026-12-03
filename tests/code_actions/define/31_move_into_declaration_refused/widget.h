#pragma once

namespace ns {
struct Impl;

struct Widget {
    int sized() const;
    int helped() const;
    friend int befriended(Widget widget);
};
}
