// A template instantiated with a pointer, or a class with an `operator->`,
// completes after `.` what `->` reaches, each item writing the `->`: through
// a generic lambda's call, a stage of a pipeline and several instantiations,
// which share a name only when each reaches it through the same operator.
// So does a dependent object that resolves to a pointer in a template
// nothing instantiates.
struct Point {
    int x;
    int y;
    void reset();
};

struct Pixel {
    int x;
    int color;
};

template <class T>
struct Owner {
    T* operator->() const;
    T* get() const;
    void reset();
};

struct Cursor {
    int x;
    void reset();
    Point* operator->() const;
};

template <class T>
struct Range {
    T& front();
};

template <class F>
struct Map {
    F f;
};

template <class F>
Map<F> map(F f);

template <class T, class F>
auto operator|(Range<T> range, Map<F> stage) -> Range<decltype(stage.f(range.front()))>;

template <class K>
struct Table {
    Point*& operator[](const K& key);
};

template <class K>
void lookup(Table<K>& table, const K& key) {
    table[key].§(uninstantiated);
}

template <class T>
void touch(T& value) {
    value.§(two_pointers);
}

template <class T>
void inspect(T& value) {
    value.§(pointer_and_owner);
}

template <class T>
void show(T& value) {
    value.§(pointer_and_object);
}

template <class T>
void move(T& value) {
    value.§(own_and_reached);
}

template <class T>
void clear(T& value) {
    value.§(both_ways);
}

void use(Point* point, Pixel* pixel, Owner<Pixel> owner, Owner<Point> held, Cursor cursor, Range<Point> points) {
    auto offset = [](auto p) { return p.§(pointer); };
    offset(point);
    auto shade = [](auto p) { return p.§(owner); };
    shade(owner);
    auto pipe = points | map([](Point& p) { return &p; }) | map([](auto p) { return p.§(pipeline); });
    touch(point);
    touch(pixel);
    inspect(point);
    inspect(owner);
    show(point);
    show(*point);
    move(cursor);
    move(point);
    clear(cursor);
    clear(held);
}
