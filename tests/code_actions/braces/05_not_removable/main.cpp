// Blocks whose braces cannot go: more than one statement, a declaration,
// nothing, an empty statement, a label closing the block, `if consteval`, a
// conditional or a pragma inside, the last statement of a statement
// expression, a function body and braces a macro writes.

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
        step();
    done:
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
    §(macro)if (ready) OPEN step(); CLOSE
    return pick(1);
}

void finish(bool ready) {
    return ({
        step();
        §(value){ ready; }
    });
}
