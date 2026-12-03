struct Grid {
    int cells[16];
    int width;
};

int area(int width, int height);

int f(Grid& grid, int row, int column) {
    grid.cells[§(value)⟦row * grid.width + column⟧] = 1;
    §(element)⟦grid.cells[row * grid.width]⟧ += 2;
    return area(§(argument)⟦grid.width * 2⟧, row);
}
