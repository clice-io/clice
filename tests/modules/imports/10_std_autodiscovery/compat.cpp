import std.compat;

int use_compat() {
    std::box b;
    return compat_answer() + b.value;
}
