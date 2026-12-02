// Escapes a raw literal cannot write as they are, a line splice among
// them or in the prefix, literals a macro writes, the name `__func__`
// stands for and user-defined literals of numbers or characters stay as
// they are.

#define TEXT "a\nb"
#define QUOTE(x) #x

const char* hex = §(hex)"\x41\n";
const char* universal = §(universal)"caf\u00e9\n";
const char* null = §(null)"a\0b";
const char* splice = §(splice)"a\
b\n";
const char* backslash_splice = §(backslash_splice)"a\\
n";
const char* spliced_prefix = §(spliced_prefix)R\
"(a\b)";
const char* macro = §(macro)TEXT;
const char* argument = QUOTE(§(argument)"a\n");

struct Length {};
Length operator""_km(unsigned long long);
Length operator""_c(char);
Length distance = §(number)1_km;
Length letter = §(character)'a'_c;

const char* name() {
    return §(function)__func__;
}
