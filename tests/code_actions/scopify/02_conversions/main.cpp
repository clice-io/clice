enum §(enum)Flag { Read = 1, Write = 2 };

int mask() {
    return Read | Write;
}

bool readable(Flag flag) {
    return flag == 1;
}
