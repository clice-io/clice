// A raw string's `R` written flush against a keyword, or against the
// literal before it, which would read it as its suffix, is set apart.

const char* path(){return§(flush)"a\\b";}
const char* joined = "a""§(joined)b\n";
