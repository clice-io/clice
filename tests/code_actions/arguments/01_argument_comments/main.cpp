struct Window {
    Window(int width, int height) {}
};

void resize(Window& window, int width, int height, bool animate = false);

void layout(Window& window, int width) {
    §(call)resize(window, width, 480, true);
    Window popup(§(construct)320, 200);
}
