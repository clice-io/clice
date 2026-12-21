/// Structural offset and byte correspondence between a non-UTF-8 file on disk
/// and the UTF-8 buffer an editor sends over LSP, used only by
/// CompilationUnit for computing consistent symbol identities across both
/// views.

module clice:syntax.encoding_map;

import :support.prelude;

namespace clice {

/// One span where the open UTF-8 buffer and the non-UTF-8 disk file differ in
/// bytes or length. Span boundaries align with unchanged ASCII text; strict
/// interiors are opaque.
struct EncodingSpan {
    /// Start offset in the BOM-free UTF-8 buffer.
    std::uint32_t begin = 0;

    /// End offset in the BOM-free UTF-8 buffer.
    std::uint32_t end = 0;

    /// Start offset in the BOM-free disk text.
    std::uint32_t disk_begin = 0;

    /// Exact bytes in the disk file covering [begin, end).
    std::string disk_bytes;
};

/// Sparse UTF-8-to-disk correspondence for a transcoded open focus buffer.
/// Ordinary UTF-8 files and disk compiles carry no map, keeping full indexing
/// at O(1) with zero overhead.
///
/// The correspondence is inferred structurally by lockstep prefix alignment at
/// ASCII control/delimiter bytes (< 0x30), which never appear as lead or trail
/// bytes in GB18030, GBK, Shift-JIS, Big5, EUC-KR, EUC-JP, or 8-bit legacy
/// encodings. Prefix alignment stops at the first mismatch so preamble builds
/// and unsaved body edits still map the unchanged prefix.
struct EncodingMap {
    /// Non-overlapping spans sorted by `begin`, covering bytes within
    /// [0, mapped_end).
    std::vector<EncodingSpan> spans;

    /// Exclusive byte bound of the UTF-8 buffer prefix aligned with disk.
    std::uint32_t mapped_end = 0;

    bool empty() const {
        return spans.empty();
    }

    /// Build a prefix correspondence between BOM-free `disk_text` and BOM-free
    /// `utf8_text` when `disk_text` is not valid UTF-8 and aligns structurally
    /// with `utf8_text`. Returns nullopt when `disk_text` is already valid
    /// UTF-8, `utf8_text` contains U+FFFD replacement characters, or no span
    /// maps before the first mismatch.
    static std::optional<EncodingMap> build(llvm::StringRef disk_text, llvm::StringRef utf8_text);

    /// Disk byte offset corresponding to a UTF-8 declaration/location offset
    /// within [0, mapped_end), or nullopt if past `mapped_end` or strictly
    /// inside an opaque span.
    std::optional<std::uint32_t> disk_offset(std::uint32_t offset) const;

    /// Exact disk bytes corresponding to UTF-8 token range [begin, end) when
    /// that range overlaps at least one span and lies cleanly on span
    /// boundaries within [0, mapped_end]. Returns nullopt when the range is
    /// unaffected (pure ASCII) or crosses an unmapped/interior boundary.
    std::optional<std::string> disk_slice(std::uint32_t begin,
                                          std::uint32_t end,
                                          llvm::StringRef utf8_text) const;
};

}  // namespace clice
