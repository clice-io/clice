// A raw string's `R` written flush against a keyword, or against the
// literal before it, which would read it as its suffix, is set apart; a
// literal whose token takes in the line splice before it is left alone.

const char* path(){return§(flush)"a\\b";}
const char* joined = "a""§(joined)b\n";
const char* spliced() {
    return\
§(splice)"a\\b";
}
