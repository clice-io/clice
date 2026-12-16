module;
#include <array>
#include <meta>
export module inventory;

namespace stock {
    static unsigned cache;
    export inline unsigned count;
}

consteval auto select_column(unsigned index) {
    return std::meta::members_of(^^stock, std::meta::access_context::current())[index];
}

static constexpr auto internal = select_column(0);
export inline constexpr auto public_column = select_column(1);
export inline constexpr auto columns = std::array{public_column, internal};

struct Column {
    unsigned* value;
};

constexpr Column storage[] = {{&stock::count}, {&stock::cache}};
constexpr auto& visible = storage[0];
constexpr auto& hidden = storage[1];
export inline constexpr auto selected = std::meta::object_of(^^visible);
export inline constexpr auto leaked = std::meta::object_of(^^hidden);
