#pragma once

namespace ns {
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

inline namespace v1 {
void §(versioned)versioned() {}
}

inline namespace v2 {
struct Outer {
    struct §(versioned_class)Hidden;
};
}

struct Outer {};

struct Split {
    int §(split)split()
#if 1
        const {
        return 1;
#endif
    }
};

#if 1
int §(conditioned)conditioned() {
    return 1;
}
#endif

int §(defines)defines() {
#define LOCAL_VALUE 3
    return LOCAL_VALUE;
}

int §(straddled)straddled()
#if 1
{
    return 1;
}
#else
{
    return 2;
}
#endif
}
