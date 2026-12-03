// Blocks whose braces cannot go: more than one statement, a declaration,
// nothing, an empty statement, `if consteval`, a conditional or a pragma
// inside, a function body, the body of a `switch` and braces a macro writes.

#define OPEN {
#define CLOSE }

void step();

constexpr int pick(int value) {
    §(consteval)if consteval {
        return value;
    } else {
        return 0;
    }
}

void run(bool ready) §(function){
    §(two)if (ready) {
        step();
        step();
    }
    §(declaration)if (ready) {
        int unused = 0;
    }
    §(empty)if (ready) {}
    §(null)if (ready) {
        ;
    }
    §(conditional)if (ready) {
#ifdef EXTRA
        step();
#endif
        step();
    }
    §(pragma)if (ready) {
#pragma clang diagnostic ignored "-Wunused"
        step();
    }
    switch (ready) §(switch){ default: step(); }
    §(macro)if (ready) OPEN step(); CLOSE
}
