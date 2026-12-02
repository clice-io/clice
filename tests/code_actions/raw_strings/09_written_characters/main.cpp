// A line break written CRLF inside a raw literal is one `\n`, and a control
// character written in it becomes an octal escape.

const char* lines = §(lines)R"(first
second)";
const char* bell = §(control)R"(ringbell)";
