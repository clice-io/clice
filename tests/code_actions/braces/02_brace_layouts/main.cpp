// Each brace takes its line along when nothing else is on it, else the
// blanks next to it; a keyword it parted from the statement keeps a space;
// a digraph brace goes the same way, and braces a line splice touches, on
// their line, the line before them or inside their token, stay.

#define STEP step();

void step();
void rest();

void run(bool ready) {
    §(allman)if (ready)
    {
        step();
    }
    §(indented)if (ready)
        { step(); }
    §(one_line)if (ready) { step(); } else { rest(); }
    if (ready) {
        step();
    } §(cuddled)else {
        rest();
    }
}

int tight(bool ready){if(ready)return 1;§(flush)else{return 2;}}

void macro(bool ready) {
    §(macro_flush)if (ready) { STEP} else rest();
}

int spliced(bool ready) {
    if (ready) return 1;
    else\
§(splice){ return 2; }
}

void lonely(bool ready) {
    §(lonely_splice)if (ready)
    \
{
        step();
    }
}

int labeled(bool ready) {
    if (ready) goto done;
    §(spliced_else)else\
{
done:
    return 1;
}
}

int indented(bool ready) {
    if (ready) goto done;
    §(spliced_indented)else\
    {
done:
        return 1;
    }
}

int twice(bool ready) {
    if (ready) goto done;
    §(spliced_twice)else\
\
{
done:
    return 1;
}
}

void digraphs(bool ready) {
    §(digraph)if (ready) <%
        step();
    %>
    §(split_digraph)if (ready)
    <\
%
        step();
    %>
}

int trailing(bool ready) {
    if (ready) return 0;
    §(trailing_splice)else{\
return 1;
    }
}
