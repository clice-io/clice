#pragma once

namespace ns {
struct Base {
    virtual void draw();
};

class Widget : public Base {
public:
    int id() const;
    void resize(int, int height);
    template <class T>
    void visit(T& visitor);
    int shifted() const;
    void draw() override;

private:
    int id_ = 0;
};

template <class T>
struct Box {
    T get() const;
    T peek() const;
    T value{};
};

int scale(int value);
int doubled(int value);
}
