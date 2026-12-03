void report(int code) {}
void (*handler)(int) = &report;
