#pragma once

struct Helper {};

namespace ui {
struct Helper {};

struct Widget {
    struct Impl;
    void draw();

    int §(size)size() const {
        return 1;
    }

    ::Helper §(make)make() const {
        return {};
    }
};
}
