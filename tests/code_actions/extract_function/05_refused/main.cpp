// The action is not offered where the code would leave the new function
// by a jump or be jumped into, return on some paths only, declare what
// the code after it needs, use a template's parameters or hold a
// preprocessor directive; a name alone stays as written.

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

void jump_into(int x) {
    if(x > 0) {
        goto again;
    }
    §(jumped_into)⟦g(x);
again:
    g(x);⟧
}

void split_conditional(int x) {
#if 1
    §(split_conditional)⟦g(x);
#endif
    g(x + 1);⟧
}

int LIMIT = 5;

int moved_definition() {
    int before = LIMIT;
    §(moved_definition)⟦g(0);
#define LIMIT 42
    g(1);⟧
#undef LIMIT
    return before;
}

int returned_name(int x) {
    return §(returned_name)⟦x⟧;
}
