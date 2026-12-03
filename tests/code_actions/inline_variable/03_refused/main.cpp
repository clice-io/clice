// A variable stays where inlining would change what the code computes:
// it is written, what its initializer reads changes before a use, a use
// is in a lambda or a type, or the initializer has another type than the
// variable.

int g(int value);

void f(int x) {
    int §(written)count = x;
    count += 1;
    int §(changed)base = x + 1;
    x = 0;
    g(base);
    int §(captured)total = x;
    auto read = [&] { return total; };
    g(read());
    int §(typed)size = 4;
    decltype(size) other = size;
    g(other);
    long §(converted)wide = x;
    g(wide);
}
