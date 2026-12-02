// Under trigraphs, `??/` ending a line splices it too: the line it
// continues keeps its blanks, and braces on a line it continues onto stay.

#define TEXT(x) #x

void print(const char*);

void run() {
    §(block){
        print(TEXT(a??/
        b));
    }
}

int labeled(bool ready) {
    if (ready) goto done;
    §(spliced_else)else??/
{
done:
    return 1;
}
}
