static int helper_a(void) { return 1; }
static int helper_b(void) { return 2; }
int entry(void) { return helper_a() + helper_b(); }
