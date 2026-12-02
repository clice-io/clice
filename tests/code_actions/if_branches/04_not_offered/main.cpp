// No swap without an else, inside a branch, for `if consteval`, for a
// condition that declares a variable, for an if a macro writes, or with a
// macro defined in one branch, which the other would then use before its
// definition.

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
    §(define)if (ready) {
#define LIMIT 1
        use(LIMIT);
    } else {
        use(LIMIT + 1);
    }
    use(pick(1));
}
