void step();
void rest();

void run(bool ready, bool done, int count) {
    §(open)if (ready) {
        if (done) step();
    } else {
        rest();
    }
    if (ready)
        §(loop)while (count > 0) {
            if (done) step();
        }
    else
        rest();
    if (ready) {
        step();
    } §(last)else {
        if (done) step();
    }
}
