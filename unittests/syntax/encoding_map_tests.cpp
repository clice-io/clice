module clice;

import :syntax.encoding_map;
import :unittests.utils;

namespace clice::testing {
namespace {

ZEST_SUITE(EncodingMap) {

ZEST_CASE(RejectsUtf8AndLossy) {
    ZEXPECT(!EncodingMap::build("int x = 1;\n", "int x = 1;\n").has_value());
    ZEXPECT(!EncodingMap::build("// 中文\nint x;\n", "// 中文\nint x;\n").has_value());

    std::string gb = "// \xd6\xd0\xce\xc4\nint x;\n";
    ZEXPECT(!EncodingMap::build(gb, "// \xef\xbf\xbd\nint x;\n").has_value());
}

ZEST_CASE(Gb18030CommentsAndLiterals) {
    // Disk GB18030 vs open UTF-8: prior-line comment, same-line comment,
    // string literal, and 4-byte GB18030 emoji (equal byte length, different bytes).
    std::string disk =
        "// \xd6\xd0\xce\xc4\n"
        "/* \xd6\xd0 */ enum { A }; enum { B };\n"
        "#define MSG \"\xd6\xd0\xce\xc4\"\n"
        "#define EMOJI \"\x94\x39\xfc\x36\"\n";
    llvm::StringRef utf8 =
        "// 中文\n"
        "/* 中 */ enum { A }; enum { B };\n"
        "#define MSG \"中文\"\n"
        "#define EMOJI \"😀\"\n";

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

    check_at("enum { A }");
    check_at("enum { B }");
    check_at("#define MSG");
    check_at("#define EMOJI");

    // Strictly inside an opaque span returns nullopt.
    auto inside = static_cast<std::uint32_t>(utf8.find("中文") + 1);
    ZEXPECT(!map->disk_offset(inside).has_value());

    // Exact disk bytes reconstructed for non-ASCII string literals.
    auto msg_begin = static_cast<std::uint32_t>(utf8.find("\"中文\""));
    auto msg_end = msg_begin + static_cast<std::uint32_t>(llvm::StringRef("\"中文\"").size());
    auto msg_disk = map->disk_slice(msg_begin, msg_end, utf8);
    ZASSERT(msg_disk.has_value());
    ZEXPECT(*msg_disk == "\"\xd6\xd0\xce\xc4\"");

    auto emoji_begin = static_cast<std::uint32_t>(utf8.find("\"😀\""));
    auto emoji_end = emoji_begin + static_cast<std::uint32_t>(llvm::StringRef("\"😀\"").size());
    auto emoji_disk = map->disk_slice(emoji_begin, emoji_end, utf8);
    ZASSERT(emoji_disk.has_value());
    ZEXPECT(*emoji_disk == "\"\x94\x39\xfc\x36\"");
}

ZEST_CASE(ShiftJisAndMixedSuffix) {
    // Shift-JIS '本' is 0x96 0x7B (trailing '{') and GB18030 '茅' is 0xC3 0xA9
    // right before ';enum{A};' without a < 0x30 delimiter.
    std::string sjis = "#define BOOK \"\x96\x7b\"\nint x;\n";
    llvm::StringRef sjis_utf8 = "#define BOOK \"本\"\nint x;\n";
    auto sjis_map = EncodingMap::build(sjis, sjis_utf8);
    ZASSERT(sjis_map.has_value());
    auto q_begin = static_cast<std::uint32_t>(sjis_utf8.find("\"本\""));
    auto q_end = q_begin + static_cast<std::uint32_t>(llvm::StringRef("\"本\"").size());
    auto slice = sjis_map->disk_slice(q_begin, q_end, sjis_utf8);
    ZASSERT(slice.has_value());
    ZEXPECT(*slice == "\"\x96\x7b\"");

    // Mixed ASCII suffix after non-ASCII identifier is trimmed so ';enum{A};' maps.
    std::string disk_mixed = "// \xd6\xd0\nint \xc3\xa9;enum{A};\n";
    llvm::StringRef utf8_mixed = "// 中\nint 茅;enum{A};\n";
    auto mixed_map = EncodingMap::build(disk_mixed, utf8_mixed);
    ZASSERT(mixed_map.has_value());
    auto enum_u = static_cast<std::uint32_t>(utf8_mixed.find("enum{A}"));
    auto enum_d = static_cast<std::uint32_t>(disk_mixed.find("enum{A}"));
    ZEXPECT(mixed_map->disk_offset(enum_u) == enum_d);
}

ZEST_CASE(CrlfAndPrefixEdit) {
    std::string disk = "// \xd6\xd0\r\nenum { A };\r\nint f() { return A; }\r\n";
    llvm::StringRef edited_utf8 = "// 中\nenum { A };\nint f() { return A + 1; }\n";

    auto map = EncodingMap::build(disk, edited_utf8);
    ZASSERT(map.has_value());

    // Declaration before the edit still maps to its exact disk offset.
    auto enum_u = static_cast<std::uint32_t>(edited_utf8.find("enum { A }"));
    auto enum_d = static_cast<std::uint32_t>(disk.find("enum { A }"));
    ZEXPECT(map->disk_offset(enum_u) == enum_d);

    // Offset at/past the edited token is unmapped.
    auto edit_u = static_cast<std::uint32_t>(edited_utf8.find("+ 1"));
    ZEXPECT(!map->disk_offset(edit_u).has_value());

    // Preamble prefix alone aligns cleanly against the full disk file.
    llvm::StringRef preamble_utf8 = "// 中\nenum { A };\n";
    auto pre_map = EncodingMap::build(disk, preamble_utf8);
    ZASSERT(pre_map.has_value());
    ZEXPECT(pre_map->mapped_end == preamble_utf8.size());
    ZEXPECT(pre_map->disk_offset(enum_u) == enum_d);
}

};  // ZEST_SUITE(EncodingMap)

}  // namespace
}  // namespace clice::testing
