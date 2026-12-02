// Each brace takes its line along when nothing else is on it, else the
// blanks next to it.

void step();
void rest();

void run(bool ready) {
    §(allman)if (ready)
    {
        step();
    }
    §(indented)if (ready)
        { step(); }
    §(one_line)if (ready) { step(); } else { rest(); }
    if (ready) {
        step();
    } §(cuddled)else {
        rest();
    }
}
