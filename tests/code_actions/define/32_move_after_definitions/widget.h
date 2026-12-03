#pragma once

struct Helper {};

namespace ui {
struct Helper {};

constexpr int padding = 2;

struct Widget {
    struct Impl;
    ~Widget();
    void draw();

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
