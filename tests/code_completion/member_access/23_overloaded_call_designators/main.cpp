struct A {
    int x;
    int y;
};

struct B {
    int a;
    int b;
};

struct C {
    int x;
    int z;
};

void take(A);
void take(B);

void pick(A);
void pick(B);
void pick(C);

struct D {
    int p;
    int q;
    int r;
};

struct E {
    int q;
    const char* p;
};

void mix(D);
void mix(E);

#define LIMIT 4

void bind(A&);
void bind(B);

void place(int, A);
void place(int, B);

int count(B);

template <int N, int M>
struct Grid {};

void lay(Grid<1, 2>, A);
void lay(Grid<1, 2>, B);

struct Info {
    int flags;
    const void* next;
};

struct Buffer {
    void begin(const Info& info, int dispatch) const;
    int begin(const Info* info, int dispatch) const noexcept;
};

void use(Buffer buffer) {
    take({ .§(either) });
    take({ .x = 1, .§(after_x) });
    pick({ .§(three) });
    pick({ .x = 1, .§(two_left) });
    mix({ .q = 1, .§(each_order) });
    place(count({ .a = 1 }), { .§(second_argument) });
    lay(Grid<1, 2>{}, { .§(after_template_arguments) });
    place(LIMIT, { .§(after_macro) });
    bind({ .§(temporary_only) });
    buffer.begin({ .§(reference_or_pointer) }, 0);
}
