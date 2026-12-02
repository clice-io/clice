// A bit-field's width and an array's bound take the value as a number; an
// enumerator named through an object is no member once scoped; an alias of
// the enum qualifies already; a variable of the enum's name does not hide it.
enum §(width)Bits { Few = 1 };

struct Flags {
    int value : Few;
};

enum §(bound)Size { Small = 4 };

int buffer[Small];

struct Holder {
    enum §(member)Color { Red };
};

Holder::Color pick(Holder holder) {
    return holder.Red;
}

enum §(alias)Shade { Dark };

using Tone = Shade;

Tone tone = Tone::Dark;

enum §(variable)Mode { Fast };

Mode select() {
    int Mode = 0;
    return Fast;
}

enum §(wide)Mask { All = 0xffffffffu };

enum §(hidden)Level { Low };

Level lowest() {
    struct Level {};
    return Low;
}

namespace palette {
enum §(namespaced)Hue { Warm };

Hue hue = Warm;
}  // namespace palette
