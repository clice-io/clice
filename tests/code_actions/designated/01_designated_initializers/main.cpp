struct Options {
    int width;
    int height;
    bool visible = true;
    const char* title;
};

Options make() {
    return §(positional){640, 480};
}

Options empty() {
    Options options§(empty){};
    return options;
}
