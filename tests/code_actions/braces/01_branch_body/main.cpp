void step();
void rest();

void run(bool ready, int count) {
    §(if)if (ready) {
        step();
    } §(else)else {
        rest();
    }
    for (int i = 0; i < count; i += 1) §(brace){
        step();
    }
    §(while)while (count > 0) {
        count -= 1;
    }
}
