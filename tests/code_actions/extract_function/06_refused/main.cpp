// The action is not offered where the code would leave the new function
// by a jump, return on some paths only, declare what the code after it
// needs, depend on where it is written, find names through the
// function's own using-directive, or use a template's parameters.

namespace tools {
int helper(int value);
}

int g(int value);

void loop(int n) {
    for(int i = 0; i < n; i += 1) {
        §(breaks)⟦if(g(i) > 0) {
            break;
        }⟧
        §(continues)⟦if(g(i) < 0) {
            continue;
        }⟧
    }
}

int partial(int x) {
    §(some_paths)⟦if(x > 0) {
        return 1;
    }⟧
    return 0;
}

void used_after(int x) {
    §(declared)⟦int* pointer = &x;⟧
    g(*pointer);
}

void named(int x) {
    §(function_name)⟦g(sizeof(__func__) + x);⟧
}

template <class T>
int generic(T value) {
    return §(template)⟦g(value) + 1⟧;
}

void jumps(int x) {
    §(into_label)⟦g(x);
again:
    g(x);⟧
    if(x > 0) {
        goto again;
    }
}

void directed(int x) {
    using namespace tools;
    §(directive)⟦helper(x);⟧
}
