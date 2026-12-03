// An array's bound and a template argument take the value as a number; an
// alias of the enum qualifies already.
enum §(bound)Size { Small = 4 };

int buffer[Small];

enum §(argument)Count { Few = 2 };

template <int N>
struct Slots {};

Slots<Few> slots;

enum §(alias)Shade { Dark };

using Tone = Shade;

Tone tone = Tone::Dark;

namespace palette {
enum §(namespaced)Hue { Warm };

Hue hue = Warm;
}  // namespace palette
