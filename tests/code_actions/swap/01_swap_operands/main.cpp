bool check(int limit, int count, int offset) {
    bool below = limit §(relation)< count;
    int total = count + offset §(sum)+ limit;
    return below && total §(equality)== 0;
}
