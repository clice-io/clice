// A value holding `)"` would end a raw literal without a delimiter: the
// delimiter grows until the value no longer holds the closing sequence.

const char* code = §(code)"R\"(x)\"";
const char* both = §(both)"R\"(x)\" R\"-(y)-\"";
const char* back = §(back)R"-(R"(x)")-";
