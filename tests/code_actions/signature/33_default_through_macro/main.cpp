// A macro writes the `=` of the default argument: the action is not
// offered.

#define EQ =
int scale(int value EQ 1) { return value; }
int main() { return scale(); }
