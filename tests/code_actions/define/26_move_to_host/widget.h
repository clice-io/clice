#pragma once

namespace ns {
class Widget {
public:
    §(constructor)Widget(int id) : id_(id) {}

    int §(id)id() const {
        return id_;
    }

    auto §(twice)twice() const {
        return id_ * 2;
    }

    void §(resize)resize(int width, int height = 1) {
        id_ = width * height;
    }

    template <class T>
    void §(visit)visit(T& visitor) {
        visitor(id_);
    }

    inline void §(touch)touch() {}

private:
    int id_;
};

int §(scale)scale(int value) {
    return value * 2;
}
}
