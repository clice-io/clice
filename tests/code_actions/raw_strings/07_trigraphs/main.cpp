// With trigraphs, `??=` outside a raw literal reads as `#`: such a literal
// does not convert to a raw one, and a raw one escapes the second `?`. A
// `??/` line splice in the prefix hides its `R`.

const char* trigraph = §(trigraph)"a??=b\n";
const char* escaped = §(escaped)"a?\?=b\n";
const char* raw = §(raw)R"(a??=b)";
const char* spliced = §(spliced)R??/
"(a\b)";
