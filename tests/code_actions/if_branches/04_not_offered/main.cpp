// No swap without an else, inside a branch, for `if consteval`, for a
// condition that declares a variable, or for an if a macro writes.

#define WHEN(c) if (c)

int make();
void use(int value);

constexpr int pick(int value) {
    §(consteval)if consteval {
        return value;
    } else {
        return 0;
    }
}

void run(bool ready) {
    §(no_else)if (ready) use(1);
    if (ready) {
        §(inside)use(1);
    } else {
        use(2);
    }
    §(declared)if (int value = make()) use(value); else use(0);
    §(macro)WHEN(ready) use(1); else use(2);
    use(pick(1));
}
