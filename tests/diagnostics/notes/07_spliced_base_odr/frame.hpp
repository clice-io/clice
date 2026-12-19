template<unsigned Width>
struct Buffer {
    char bytes[Width];
};
inline constexpr auto layout = ^^Buffer;
struct WireFrame : [:layout:]<FRAME_WIDTH> {};
