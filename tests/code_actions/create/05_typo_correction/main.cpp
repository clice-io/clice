// The compiler corrects the name to one that exists; the call still offers
// the function it names.
int tally1(int value);

int use() {
    int total = §(call)tally(1);
    return total;
}
