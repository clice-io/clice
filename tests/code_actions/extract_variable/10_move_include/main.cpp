// Moving the variable needs std::move: the file gains the include
// declaring it when nothing before the statement does.

struct Buffer {
    Buffer(int size);
    Buffer(Buffer&&);
    Buffer(const Buffer&) = delete;
    ~Buffer();
};

Buffer make(int size);
void consume(Buffer buffer);

void f(int n) {
    consume(§(moved)⟦make(n)⟧);
}
