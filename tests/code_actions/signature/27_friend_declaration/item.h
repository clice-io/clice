#pragma once
struct Item {
    friend void reset(Item& item);
    friend void clear(Item& item);
    int count = 0;
};
void reset(Item& item);
