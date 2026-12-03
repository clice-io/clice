// A range `for` offers its body on its keyword, and an `else` after it
// keeps the braces of a body ending in an `if` of its own.

void step();
void rest();

void run(bool ready, int (&list)[3]) {
    §(keyword)for (int item : list) {
        step();
    }
    if (ready) §(dangling){
        for (int item : list) if (item) step();
    } else {
        rest();
    }
}
