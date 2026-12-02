#pragma once

namespace ns {
int helper(long);

struct Widget {
    Widget(int id) : §(initializer)id_(id) {}

    auto §(lambda)lambda() const {
        return [] { return 1; };
    }

    int §(guarded)guarded() try {
        return id_;
    } catch(...) {
        return 0;
    }

    int §(calls)calls() const {
        return helper(0);
    }

    int §(commented)commented() const // the id
    {
        return id_;
    }

    friend int befriended(Widget widget);

    int id_;
};

int §(befriended)befriended(Widget widget) {
    return widget.id_;
}

inline int early();

int §(early)early() {
    return 1;
}

auto redeclared();

auto §(redeclared)redeclared() {
    return 1;
}

int scaled(int factor);

int §(defaults)scaled(int factor = 2) {
    return factor;
}
}
