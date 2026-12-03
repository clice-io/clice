// A macro naming itself is expanded neither one level nor fully: its name
// left in the expansion would expand again.

int twice(int x);
#define twice(x) (twice(x) + twice(x))

void f(int a) {
    int doubled = §(self)twice(a);
}
