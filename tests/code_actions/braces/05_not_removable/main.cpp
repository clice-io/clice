// Blocks whose braces cannot go: more than one statement, a declaration,
// labeled or not, nothing, an empty statement, a label closing the block,
// directly or after a loop, a statement ending in an `if` that an `else`
// another configuration compiles would follow, `if consteval`, a
// conditional, a pragma or a pragma operator inside, the last statement of a
// statement expression, a function body, the body of a `switch` or a `do`,
// a `try` block and braces a macro writes.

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

int run(bool ready) §(function){
    §(two)if (ready) {
        step();
        step();
    }
    §(declaration)if (ready) {
        int unused = 0;
    }
    §(empty)if (ready) {}
    §(label)if (ready) {
    done:
    }
    §(loop_label)if (ready) {
        while (!ready)
        again:
    }
    §(labeled_declaration)if (ready) {
    named:
        int unused = 0;
    }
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
    §(pragma_operator)if (ready) {
        _Pragma("clang fp contract(fast)")
        step();
    }
    switch (ready) §(switch){ default: step(); }
    do §(do){ step(); } while (!ready);
    try §(try){ step(); } catch (...) {}
    §(other_else)if (ready) {
        if (!ready) step();
    }
#ifdef VERBOSE
    else
        step();
#endif
    §(macro)if (ready) OPEN step(); CLOSE
    return pick(1);
}

void finish(bool ready) {
    return ({
        step();
        §(value){ ready; }
    });
}
