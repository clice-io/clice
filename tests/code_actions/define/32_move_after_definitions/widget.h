#pragma once

struct Helper {};

namespace ui {
struct Helper {};
struct Part;

constexpr int padding = 2;

struct Widget {
    struct Impl;
    ~Widget();
    void draw();
    Part §(part)part() const;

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
