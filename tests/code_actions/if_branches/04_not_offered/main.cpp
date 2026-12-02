// No swap without an else, inside a branch, for `if consteval`, for a
// condition that declares a variable, for an if a macro writes, with a
// macro defined or a pragma operator in a branch, which the other would then
// meet out of order, for a branch or a condition a macro writes along with
// more, for a branch that is a label closing the block, or for an `else`
// ending in an `if` without `else` inside a range `for`.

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
    §(pragma_operator)if (ready) {
        _Pragma("clang diagnostic ignored \"-Wunused-value\"")
        use(1);
    } else {
        use(2);
    }
    §(pair)if (ready) use(0); else PAIR()
    §(init_macro)if (INIT_AND_TEST) use(1); else use(2);
    use(pick(1));
}

void label(bool ready) {
    §(label)if (ready) use(1); else done:
}

void range_for(bool ready, int (&list)[3]) {
    §(range_for)if (ready) use(1); else for (int item : list) if (item) use(item);
}
