void first();
void second();
void third();

void pick(int value) {
    §(outer)if (value == 1) {
        first();
    } else §(inner)if (value == 2) {
        second();
    } else {
        third();
    }
    §(open_else)if (value == 1)
        first();
    else
        for (; value > 0; value -= 1)
            if (value == 2) second();
}
