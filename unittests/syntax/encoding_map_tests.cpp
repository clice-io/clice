module clice;

import :syntax.encoding_map;
import :unittests.utils;

namespace clice::testing {
namespace {

ZEST_SUITE(EncodingMap) {

ZEST_CASE(RejectsUTF8AndLossy) {
    ZEXPECT(!EncodingMap::build("int x = 1;\n", "int x = 1;\n").has_value());
    ZEXPECT(!EncodingMap::build("// 中文\nint x;\n", "// 中文\nint x;\n").has_value());

    std::string gb = "// \xd6\xd0\xce\xc4\nint x;\n";
    ZEXPECT(!EncodingMap::build(gb, "// \xef\xbf\xbd\nint x;\n").has_value());

    // A U+FFFD in the body stops mapping there without dropping the valid
    // preamble prefix, keeping preamble and full-file builds consistent.
    std::string disk_with_body = "// \xd6\xd0\nint a;\n// \xce\xc4\nint b;\n";
    std::string utf8_lossy_body = "// 中\nint a;\n// \xef\xbf\xbd\nint b;\n";
    auto prefix = EncodingMap::build(disk_with_body, utf8_lossy_body);
    ZASSERT(prefix.has_value());
    auto a_u = static_cast<std::uint32_t>(utf8_lossy_body.find("int a;"));
    auto a_d = static_cast<std::uint32_t>(disk_with_body.find("int a;"));
    auto b_u = static_cast<std::uint32_t>(utf8_lossy_body.find("int b;"));
    ZEXPECT(prefix->disk_offset(a_u) == a_d);
    ZEXPECT(!prefix->disk_offset(b_u).has_value());

    // Prefix/suffix/delimiter mismatches and non-ASCII vs ASCII segments stop alignment.
    ZEXPECT(!EncodingMap::build("int a = 1; // \xd6\xd0\n", "int b = 1; // 中\n").has_value());
    ZEXPECT(!EncodingMap::build("foo\xd6\xd0;\n", "bar中;\n").has_value());
    ZEXPECT(!EncodingMap::build("\xd6\xd0;x\n", "中;y\n").has_value());
    ZEXPECT(!EncodingMap::build("ascii // \xd6\xd0\n", "中 // 中\n").has_value());
    ZEXPECT(!EncodingMap::build("a(\xd6\xd0)\n", "a[\xe4\xb8\xad]\n").has_value());
}

ZEST_CASE(GB18030CommentsAndLiterals) {
    std::string disk =
        "int lead;\n"
        "// \xd6\xd0\xce\xc4\n"
        "/* \xd6\xd0 */ enum { A }; enum { B };\n"
        "#define MSG \"\xd6\xd0\xce\xc4\"\n"
        "#define MULTI \"\xd6\xd0 \xce\xc4\"\n"
        "#define EMOJI \"\x94\x39\xfc\x36\"\n";
    llvm::StringRef utf8 = R"src(int lead;
// 中文
/* 中 */ enum { A }; enum { B };
#define MSG "中文"
#define MULTI "中 文"
#define EMOJI "😀"
)src";

    auto map = EncodingMap::build(disk, utf8);
    ZASSERT(map.has_value());
    ZEXPECT(map->mapped_end == utf8.size());

    auto check_at = [&](llvm::StringRef needle) {
        auto u_pos = utf8.find(needle);
        auto d_pos = disk.find(needle.str());
        ZASSERT(u_pos != llvm::StringRef::npos);
        ZASSERT(d_pos != std::string::npos);
        auto mapped = map->disk_offset(static_cast<std::uint32_t>(u_pos));
        ZASSERT(mapped.has_value());
        ZEXPECT(*mapped == d_pos);
    };

    check_at("int lead;");
    check_at("enum { A }");
    check_at("enum { B }");
    check_at("#define MSG");
    check_at("#define EMOJI");

    // Span start maps to disk_begin; strict interior and mapped_end return nullopt.
    auto span_start = static_cast<std::uint32_t>(utf8.find("中文"));
    ZEXPECT(map->disk_offset(span_start) == disk.find("\xd6\xd0\xce\xc4"));
    ZEXPECT(!map->disk_offset(span_start + 1).has_value());
    ZEXPECT(!map->disk_offset(map->mapped_end).has_value());

    auto check_slice = [&](llvm::StringRef token, llvm::StringRef expected_disk) {
        auto begin = static_cast<std::uint32_t>(utf8.find(token));
        auto end = begin + static_cast<std::uint32_t>(token.size());
        auto slice = map->disk_slice(begin, end, utf8);
        ZASSERT(slice.has_value());
        ZEXPECT(*slice == expected_disk);
    };

    check_slice(R"("中文")", "\"\xd6\xd0\xce\xc4\"");
    check_slice(R"("中 文")", "\"\xd6\xd0 \xce\xc4\"");
    check_slice(R"("😀")", "\"\x94\x39\xfc\x36\"");

    // Pure-ASCII slice and partial-span crossing both return nullopt.
    auto lead_begin = static_cast<std::uint32_t>(utf8.find("lead"));
    ZEXPECT(!map->disk_slice(lead_begin, lead_begin + 4, utf8).has_value());
    auto msg_begin = static_cast<std::uint32_t>(utf8.find(R"("中文")"));
    ZEXPECT(!map->disk_slice(msg_begin, msg_begin + 2, utf8).has_value());
    ZEXPECT(!map->disk_slice(msg_begin + 2, msg_begin + 7, utf8).has_value());
}

ZEST_CASE(ShiftJISAndMixedPrefixSuffix) {
    // Shift-JIS '本' is 0x96 0x7B (trailing '{'); mixed ASCII prefix and suffix
    // around a non-ASCII byte sequence trim to the inner non-ASCII span.
    std::string sjis = "#define BOOK \"\x96\x7b\"\nint x;\n";
    llvm::StringRef sjis_utf8 = R"(#define BOOK "本"
int x;
)";
    auto sjis_map = EncodingMap::build(sjis, sjis_utf8);
    ZASSERT(sjis_map.has_value());
    auto q_begin = static_cast<std::uint32_t>(sjis_utf8.find(R"("本")"));
    auto q_end = q_begin + static_cast<std::uint32_t>(llvm::StringRef(R"("本")").size());
    auto slice = sjis_map->disk_slice(q_begin, q_end, sjis_utf8);
    ZASSERT(slice.has_value());
    ZEXPECT(*slice == "\"\x96\x7b\"");

    std::string disk_mixed = "// \xd6\xd0\nint p_\xc3\xa9;enum{A};\n";
    llvm::StringRef utf8_mixed = R"(// 中
int p_茅;enum{A};
)";
    auto mixed_map = EncodingMap::build(disk_mixed, utf8_mixed);
    ZASSERT(mixed_map.has_value());
    auto p_u = static_cast<std::uint32_t>(utf8_mixed.find("p_"));
    auto p_d = static_cast<std::uint32_t>(disk_mixed.find("p_"));
    ZEXPECT(mixed_map->disk_offset(p_u) == p_d);
    auto enum_u = static_cast<std::uint32_t>(utf8_mixed.find("enum{A}"));
    auto enum_d = static_cast<std::uint32_t>(disk_mixed.find("enum{A}"));
    ZEXPECT(mixed_map->disk_offset(enum_u) == enum_d);
}

ZEST_CASE(CRLFAndPrefixEdit) {
    std::string disk = "// \xd6\xd0\r\nenum { A };\r\nint f() { return A; }\r\n";
    llvm::StringRef edited_utf8 = R"(// 中
enum { A };
int f() { return A + 1; }
)";

    auto map = EncodingMap::build(disk, edited_utf8);
    ZASSERT(map.has_value());

    auto enum_u = static_cast<std::uint32_t>(edited_utf8.find("enum { A }"));
    auto enum_d = static_cast<std::uint32_t>(disk.find("enum { A }"));
    ZEXPECT(map->disk_offset(enum_u) == enum_d);

    auto edit_u = static_cast<std::uint32_t>(edited_utf8.find("+ 1"));
    ZEXPECT(!map->disk_offset(edit_u).has_value());

    llvm::StringRef preamble_utf8 = R"(// 中
enum { A };
)";
    auto pre_map = EncodingMap::build(disk, preamble_utf8);
    ZASSERT(pre_map.has_value());
    ZEXPECT(pre_map->mapped_end == preamble_utf8.size());
    ZEXPECT(pre_map->disk_offset(enum_u) == enum_d);
}

};  // ZEST_SUITE(EncodingMap)

}  // namespace
}  // namespace clice::testing
