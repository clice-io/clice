// Where the use does not tell the type of the result, or an argument has
// no spelling, nothing is declared.
int use() {
    auto made = §(deduced)make();
    int sum = §(arithmetic)total() + 1;
    §(lambda)run_later([] {});
    return made + sum;
}
