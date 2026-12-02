// Under trigraphs, `??/` ending a line splices it too: the line it
// continues keeps its blanks.

#define TEXT(x) #x

void print(const char*);

void run() {
    §(block){
        print(TEXT(a??/
        b));
    }
}
