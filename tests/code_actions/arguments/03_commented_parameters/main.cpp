int create_image(int /* depth */, int /* format */, char* /* data */);

int draw(char* pixels) {
    return §(call)create_image(24, 2, pixels);
}
