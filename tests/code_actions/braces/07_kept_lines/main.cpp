// A line inside a raw string keeps its blanks; a block whose first
// statement shares its brace's line keeps its indentation.

void print(const char*);

void text() {
    §(raw){
        print(R"(first
        second)");
    }
    §(shared){ print("a");
        print("b"); }
}
