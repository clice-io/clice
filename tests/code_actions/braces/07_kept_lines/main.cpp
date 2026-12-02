// A line a splice continues keeps its blanks, which part two tokens, and so
// does a line inside a raw string; a block whose first statement shares its
// brace's line keeps its indentation.

#define TEXT(x) #x

void print(const char*);

const char* text() {
    §(splice){
        print(TEXT(a\
        b));
    }
    §(raw){
        print(R"(first
        second)");
    }
    §(shared){ print("a");
        print("b"); }
    return "";
}
