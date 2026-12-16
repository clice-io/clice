template<unsigned Rows, unsigned Columns>
struct Grid {
    int cells[Rows][Columns];
};

template<auto... Dimensions>
using Table = Grid<§(dimensions)[:Dimensions:]...>;

constexpr unsigned rows = 3;
constexpr unsigned columns = 5;
static_assert(sizeof(Table<^^rows, ^^columns>) == rows * columns * sizeof(int));
