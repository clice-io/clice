// The explicit instantiation names the parameters' types, which the change
// does not write: it keeps the change from being made.

template <class T>
T scale(T value, int factor) {
    return value * factor;
}

template int scale<int>(int, int);

int main() { return scale(2, 3); }
