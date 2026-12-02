// Branches of different forms trade places with the `;` ending them; a
// branch a macro writes moves whole, its own `;` included; conditionals
// inside one branch move with it, one spanning both or opened before the
// branch stops the swap; the
// condition after an init statement is the one negated; a branch moved
// flush against `else` keeps a space after it; a line comment inside the
// parentheses a `!` loses keeps its line break; a dependent `!x` stays, as
// an instantiation may call its own `operator!`; a line splice alone parts
// nothing from the branch moved next to it.

#define CHECK(x) do { if (!(x)) fail(); } while (0);
#define READY(x) x == 1
#define STEP() step()
#define STEP_STATEMENT step();

void fail();
int step();

int run(int value) {
    §(mixed)if (value) {
        step();
    } else
        return 1;
    §(macro_branch)if (value) step(); else CHECK(value)
    §(macro_call)if (value) STEP(); else fail();
    §(macro_condition)if (READY(value)) step(); else fail();
    §(init)if (int next = step(); next > value) step(); else fail();
    §(attributes)if (value) [[likely]] step(); else [[unlikely]] fail();
    §(inner_conditional)if (value) {
#ifdef FAST
        step();
#else
        fail();
#endif
    } else {
        step();
    }
    §(spanning)if (value)
#ifdef FAST
        step();
#else
        fail();
#endif
    else
        fail();
    §(flush)if(value)return 1;else{return 2;}
    §(commented)if (!(value // why
        )) step(); else fail();
    §(macro_flush)if (value) { step(); }else STEP_STATEMENT
    §(splice)if (value) return 1;
    else\
{ return 2; }
#ifdef FAST
    if (value > 1) {
#else
    §(split_head)if (value) {
#endif
        step();
    } else {
        fail();
    }
    return 0;
}

template <class T>
void negate(T value) {
    §(dependent)if (!value) step(); else fail();
}
