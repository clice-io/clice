#pragma once

namespace ns {
class Widget {
public:
    int id() const;
    void resize(int, int height);
    template <class T>
    void visit(T& visitor);
    int shifted() const;

private:
    int id_ = 0;
};

int scale(int value);
}
