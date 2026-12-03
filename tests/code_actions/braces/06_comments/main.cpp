// Comments inside and after the braces stay where they are.

void step();

void run(bool ready) {
    §(inside)if (ready) { // ready now
        // the only step
        step();
    } // done
}
