// The object of a call through an explicit object parameter is no argument.
struct Canvas {
    void draw(this Canvas& self, int width, int height);
};

void use(Canvas canvas) {
    canvas.§(member)draw(10, 20);
}
