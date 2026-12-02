// With trigraphs, `??=` outside a raw literal reads as `#`: such a literal
// does not convert to a raw one, and a raw one escapes the second `?`.

const char* trigraph = §(trigraph)"a??=b\n";
const char* escaped = §(escaped)"a?\?=b\n";
const char* raw = §(raw)R"(a??=b)";
