module clice;

import :syntax.encoding_map;

namespace clice {

namespace {

bool is_delimiter(char ch) {
    return static_cast<unsigned char>(ch) < 0x30;
}

bool has_non_ascii(llvm::StringRef text) {
    return ranges::any_of(text, [](char ch) { return static_cast<unsigned char>(ch) >= 0x80; });
}

}  // namespace

std::optional<EncodingMap> EncodingMap::build(llvm::StringRef disk_text,
                                              llvm::StringRef utf8_text) {
    if(disk_text.empty() || utf8_text.empty()) {
        return std::nullopt;
    }
    if(simdjson::validate_utf8(disk_text.data(), disk_text.size())) {
        return std::nullopt;
    }
    // U+FFFD indicates lossy decoding; do not pair lossy text with disk bytes.
    if(utf8_text.contains("\xEF\xBF\xBD")) {
        return std::nullopt;
    }

    EncodingMap map;
    std::size_t d = 0;
    std::size_t u = 0;
    std::size_t dn = disk_text.size();
    std::size_t un = utf8_text.size();

    while(u < un && d < dn) {
        std::size_t d_end = d;
        while(d_end < dn && !is_delimiter(disk_text[d_end])) {
            d_end += 1;
        }
        std::size_t u_end = u;
        while(u_end < un && !is_delimiter(utf8_text[u_end])) {
            u_end += 1;
        }

        auto disk_seg = disk_text.slice(d, d_end);
        auto utf8_seg = utf8_text.slice(u, u_end);
        if(!has_non_ascii(utf8_seg)) {
            if(disk_seg != utf8_seg) {
                map.mapped_end = static_cast<std::uint32_t>(u);
                break;
            }
        } else {
            if(!has_non_ascii(disk_seg)) {
                map.mapped_end = static_cast<std::uint32_t>(u);
                break;
            }
            std::size_t prefix_len = 0;
            while(prefix_len < utf8_seg.size() &&
                  static_cast<unsigned char>(utf8_seg[prefix_len]) < 0x80) {
                prefix_len += 1;
            }
            if(disk_seg.size() < prefix_len ||
               disk_seg.take_front(prefix_len) != utf8_seg.take_front(prefix_len)) {
                map.mapped_end = static_cast<std::uint32_t>(u);
                break;
            }

            std::size_t suffix_len = 0;
            while(suffix_len < utf8_seg.size() - prefix_len &&
                  static_cast<unsigned char>(utf8_seg[utf8_seg.size() - 1 - suffix_len]) < 0x80) {
                suffix_len += 1;
            }
            if(suffix_len > 0) {
                if(disk_seg.size() <= prefix_len + suffix_len ||
                   disk_seg.take_back(suffix_len) != utf8_seg.take_back(suffix_len) ||
                   !has_non_ascii(disk_seg.slice(prefix_len, disk_seg.size() - suffix_len))) {
                    map.mapped_end = static_cast<std::uint32_t>(u);
                    break;
                }
            }

            map.spans.push_back(EncodingSpan{
                .begin = static_cast<std::uint32_t>(u + prefix_len),
                .end = static_cast<std::uint32_t>(u_end - suffix_len),
                .disk_begin = static_cast<std::uint32_t>(d + prefix_len),
                .disk_bytes = disk_seg.slice(prefix_len, disk_seg.size() - suffix_len).str(),
            });
        }

        map.mapped_end = static_cast<std::uint32_t>(u_end);
        if(u_end == un || d_end == dn) {
            break;
        }
        if(disk_text[d_end] == '\r' && d_end + 1 < dn && disk_text[d_end + 1] == '\n' &&
           utf8_text[u_end] == '\n') {
            map.spans.push_back(EncodingSpan{
                .begin = static_cast<std::uint32_t>(u_end),
                .end = static_cast<std::uint32_t>(u_end + 1),
                .disk_begin = static_cast<std::uint32_t>(d_end),
                .disk_bytes = "\r\n",
            });
            d = d_end + 2;
            u = u_end + 1;
            map.mapped_end = static_cast<std::uint32_t>(u);
            continue;
        }
        if(disk_text[d_end] != utf8_text[u_end]) {
            break;
        }
        d = d_end + 1;
        u = u_end + 1;
        map.mapped_end = static_cast<std::uint32_t>(u);
    }

    if(map.spans.empty()) {
        return std::nullopt;
    }
    return map;
}

std::optional<std::uint32_t> EncodingMap::disk_offset(std::uint32_t offset) const {
    if(spans.empty() || offset >= mapped_end) {
        return std::nullopt;
    }
    auto it = ranges::upper_bound(spans, offset, {}, &EncodingSpan::end);
    if(it != spans.end()) {
        if(offset > it->begin) {
            return std::nullopt;
        }
        if(offset == it->begin) {
            return it->disk_begin;
        }
    }
    if(it == spans.begin()) {
        return offset;
    }
    auto& prev = *std::prev(it);
    return prev.disk_begin + static_cast<std::uint32_t>(prev.disk_bytes.size()) +
           (offset - prev.end);
}

std::optional<std::string> EncodingMap::disk_slice(std::uint32_t begin,
                                                   std::uint32_t end,
                                                   llvm::StringRef utf8_text) const {
    if(spans.empty() || begin >= end || end > mapped_end || end > utf8_text.size()) {
        return std::nullopt;
    }
    auto it = ranges::upper_bound(spans, begin, {}, &EncodingSpan::end);
    if(it == spans.end() || it->begin >= end) {
        return std::nullopt;
    }
    if(it->begin < begin) {
        return std::nullopt;
    }

    std::string out;
    out.reserve(end - begin);
    std::uint32_t cursor = begin;
    while(it != spans.end() && it->begin < end) {
        if(it->end > end) {
            return std::nullopt;
        }
        out.append(utf8_text.slice(cursor, it->begin));
        out.append(it->disk_bytes);
        cursor = it->end;
        it += 1;
    }
    out.append(utf8_text.slice(cursor, end));
    return out;
}

}  // namespace clice
