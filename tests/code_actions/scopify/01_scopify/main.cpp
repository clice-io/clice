enum §(enum)Color { Red, Green, Blue = Green + 1 };

struct Palette {
    Color primary = Red;
};

bool warm(Color color) {
    switch(color) {
        case Red: return true;
        case Color::Green:
        case Blue: return false;
    }
    return color == Green;
}
