// Encoding prefixes and user-defined suffixes stay; of literals written one
// after another, only the one under the cursor changes.

struct Text {};
Text operator""_text(const char*, unsigned long);

const char8_t* utf8 = §(utf8)u8"a\nb";
const wchar_t* wide = §(wide)LR"(a\b)";
const char16_t* utf16 = §(utf16)u"tab\there";
const char32_t* utf32 = §(utf32)UR"(x"y)";
Text text = §(suffix)"a\\b"_text;
const char* joined = "first\n" §(second)"second\n";
