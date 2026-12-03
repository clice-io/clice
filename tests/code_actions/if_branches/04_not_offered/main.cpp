// No swap without an else, inside a branch, for `if consteval`, for a
// condition that declares a variable, for an if a macro writes, with a
// directive in it, for a branch or a condition a macro writes along with
// more, or for an `else` ending in an `if` without `else`.

#define WHEN(c) if (c)
#define PAIR() use(1); use(2);
#define INIT_AND_TEST int next = make(); next > 0

int make();
void use(int value);

constexpr int pick(int value) {
    §(consteval)if consteval {
        return value;
    } else {
        return 0;
    }
}

void run(bool ready, int (&list)[3]) {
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
    §(pair)if (ready) use(0); else PAIR()
    §(init_macro)if (INIT_AND_TEST) use(1); else use(2);
    §(range_for)if (ready) use(1); else for (int item : list) if (item) use(item);
    use(pick(1));
}
