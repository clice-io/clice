// A line break written CRLF inside a raw literal is one `\n`; a raw literal
// holding another control character stays, as a `static_assert` message
// rejects its numeric escape.

const char* lines = §(lines)R"(first
second)";
const char* bell = §(control)R"(ringbell)";
