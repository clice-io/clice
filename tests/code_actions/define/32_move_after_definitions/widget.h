#pragma once

struct Helper {};

namespace ui {
struct Helper {};
struct Part;

template <class T>
struct Slot;

constexpr int padding = 2;

struct §(widget)Widget {
    struct Impl;
    ~Widget();
    void draw();
    Part §(part)part() const;
    Slot<int> §(slot)slot() const;

    int §(size)size() const {
        return 1;
    }

    ::Helper §(make)make() const {
        return {};
    }

    int §(padded)padded() const {
        return ui::padding;
    }
};
}
