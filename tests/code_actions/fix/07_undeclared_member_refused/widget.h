#pragma once

#define level 3

struct Base {};
struct Derived;
Derived& get_derived();

class Widget {
public:
    Widget();

private:
    int id_ = 0;
};

#undef level
