// The type the use takes the result as: none for a call standing alone, a
// truth value for a condition, the return type of the function returning it.
struct Size {
    int width;
};

int area(const Size& size) {
    §(statement)log_size(size, size.width);
    if(§(condition)is_square(size)) {
        return 0;
    }
    return §(returned)fallback_area();
}
