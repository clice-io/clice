struct Size {
    int width;
    int height;
};

bool fits(Size outer, Size inner) {
    return §(check)⟦inner.width <= outer.width && inner.height <= outer.height⟧;
}

int& cell(int* cells, int row, int width) {
    return §(element)⟦cells[row * width]⟧;
}

int& larger(int& a, int& b) {
    return §(either)⟦a > b ? a : b⟧;
}
