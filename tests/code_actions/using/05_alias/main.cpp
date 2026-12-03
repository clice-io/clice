namespace geo {

template <class T>
struct Grid {
    T cell;
};

}  // namespace geo

§(alias)using Board = geo::Grid<int>;

int count(const geo::Grid<int>& grid) {
    geo::Grid<int> copy = grid;
    geo::Grid<long> other{0};
    return copy.cell + static_cast<int>(other.cell);
}
