void step();

int run(int kind) {
    step();
    §(block){
        step();
        step();
    }
    §(declaring){
        int local = kind;
        step();
    }
    switch (kind) {
    case 1: §(case){
        step();
        break;
    }
    }
    return kind;
}
