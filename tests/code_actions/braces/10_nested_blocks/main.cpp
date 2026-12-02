// A block that is a branch's only statement takes the branch's place, but
// not where it declares a name the head of the `if` or the loop declares
// too: the outermost block of the body may not declare it again.

void use(int);

void run(int count) {
    §(shadowing)if (int value = count) {
        {
            int value = 0;
            use(value);
        }
    }
    for (int index = 0; index < count; index += 1) §(loop){
        {
            int index = 0;
            use(index);
        }
    }
    §(plain)if (count) {
        {
            int value = 0;
            use(value);
        }
    }
}
