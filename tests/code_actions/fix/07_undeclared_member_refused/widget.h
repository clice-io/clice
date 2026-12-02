#pragma once

#define level 3

struct Base {};
struct Derived;
Derived& get_derived();

int make_value();

class Widget {
public:
    Widget();
    static double make_value();

private:
    int id_ = 0;
};

#undef level
