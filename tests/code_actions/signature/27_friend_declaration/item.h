#pragma once
struct Item {
    friend void reset(Item& item);
    int count = 0;
};
void reset(Item& item);
