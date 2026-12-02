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

void pick(double);

struct Picker {
    void §(picks)picks() const {
        pick(1);
    }
};

void pick(int);

int hidden = 1;

namespace inner {
struct Reader {
    int §(reads)reads() const {
        return hidden;
    }
};

int hidden = 2;
}

void started();

[[gnu::cold]] void §(attributed)started() {}

inline namespace v1 {
void §(versioned)versioned() {}
}

constexpr int level = 1;

int §(leveled)leveled() {
    return level;
}

#define level 3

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

struct Friendly {
    friend auto made();
};

auto §(made)made() {
    return 1;
}

template <const int* P>
struct Pointing {};

struct Maker {
    auto §(pointing)pointing() const {
        return Pointing<&secret>{};
    }

    static const int secret;
};

namespace other {
int picked(long);
}

using namespace other;

struct Caller {
    int §(through)through() const {
        return picked(1);
    }
};

int picked(int);

template <template <class> class C>
struct Holding {};

struct Making {
    auto §(holding)holding() const {
        return Holding<Later>{};
    }

    template <class T>
    struct Later {};
};

int §(literal)literal() {
    const char* text = R"(one
    two)";
    return text[0];
}

#if 1
int §(conditioned)conditioned() {
    return 1;
}
#endif

int §(defines)defines() {
#define LOCAL_VALUE 3
    return LOCAL_VALUE;
}

#define OVERRIDE override

struct Hook {
    virtual void hook();
};

struct Hooked : Hook {
    void §(hooked)hook() OVERRIDE {}
};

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
