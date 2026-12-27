module clice:index.indexing.tu_index;

import :index.shard.instantiations;
import :index.shard;
import :index.symbol;
import :support.prelude;

namespace clice::index {

/// A variant's identity or an instantiation's key as the file at `path`
/// knows it. The same bytes at another path — a header copied, an install
/// moved — are stored for that path or not at all, so what a unit may leave
/// out is told per file.
inline std::uint64_t known_at(llvm::StringRef path, std::uint64_t hash) {
    return hash ^ llvm::xxh3_64bits(path);
}

/// Zero-copy reader over a TU index blob: the tree, the per-file blob
/// hashes and the blob bytes themselves are read straight off the
/// serialized bytes — a new variant's bytes are sliced out and written or
/// merged without ever decoding the TU index around them — and symbol
/// names are touched only when a consumer genuinely needs them. TU-wide
/// accessors on an empty reader answer empty/zero; per-element accessors
/// require an in-range position, and none is in range on an empty reader
/// (every count is 0).
class TUIndex {
public:
    TUIndex() = default;

    /// Read TU index bytes in place, the caller keeping them alive; bytes
    /// not readable_in_place are copied. Verification gates the format
    /// version and bounds
    /// every path id the tree, the symbol table and the sections carry;
    /// corrupt bytes load as an empty reader.
    /// Section blob bytes are verified per section: structurally by
    /// section_shard on first use, or hash-checked and wrapped by
    /// verify_shards in one pass.
    static TUIndex from_bytes(llvm::StringRef data);

    /// Adopt an owning buffer of TU index bytes (a mapped `.pch.idx`, a
    /// session's IPC result), copied when they are not readable_in_place.
    /// Same verification as from_bytes.
    static TUIndex from_buffer(std::unique_ptr<llvm::MemoryBuffer> buffer);

    /// Whether this reader holds a TU index blob.
    bool loaded() const {
        return !data.empty();
    }

    /// The TU index bytes backing this reader.
    llvm::StringRef bytes() const {
        return data;
    }

    std::int64_t built_at() const;

    std::uint32_t path_count() const;

    /// The focus file's path id: always the last, by IncludeTree
    /// convention.
    std::uint32_t focus_file() const {
        return path_count() - 1;
    }

    llvm::StringRef path(std::uint32_t id) const;

    std::uint64_t content_hash(std::uint32_t id) const;

    std::uint32_t spelled_path_count() const;

    llvm::StringRef spelled_path(std::uint32_t i) const;

    /// The places the parse's failed lookups looked that held no file.
    std::uint32_t absent_count() const;

    llvm::StringRef absent(std::uint32_t i) const;

    std::uint32_t overlay_count() const;

    llvm::StringRef overlay_path(std::uint32_t i) const;

    std::uint64_t overlay_hash(std::uint32_t i) const;

    std::uint32_t alias_count() const;

    llvm::StringRef alias_path(std::uint32_t i) const;

    llvm::StringRef alias_target(std::uint32_t i) const;

    /// A line naming a file the parse does not enter (IncludeTree::Link),
    /// its file a path id of this TU index.
    struct Link {
        std::uint32_t file = 0;

        std::uint32_t line = 0;

        std::uint32_t column = 0;

        llvm::StringRef target;
    };

    std::uint32_t link_count() const;

    Link link(std::uint32_t i) const;

    std::uint32_t node_count() const;

    /// One node of the include tree, its file a path id of this TU index.
    IncludeNode node(std::uint32_t i) const;

    std::uint32_t section_count() const;

    std::uint32_t section_path(std::uint32_t i) const;

    std::uint64_t section_hash(std::uint32_t i) const;

    /// One section's shard blob bytes, borrowing the TU index; empty for
    /// a variant the receiver already stores (TUIndexOptions::known_variants).
    llvm::StringRef section_blob(std::uint32_t i) const;

    /// section_shard of `path_id`'s section, or an empty shard when the
    /// file has none.
    const Shard& shard_of(std::uint32_t path_id) const;

    /// A reader over section `section`'s entries, wrapped on first use and
    /// cached for the TU index's lifetime (the wrap verifies the blob and
    /// later materializes its line table). An empty shard when its blob
    /// fails verification.
    const Shard& section_shard(std::uint32_t section) const;

    /// Wrap every section's blob in one pass, checking its bytes against
    /// the recorded section hash on top of structural verification — the
    /// load gate for persisted TU indexes, where a corrupt blob must read
    /// as "pair missing" and rebuild instead of silently serving wrong
    /// entries or nothing.
    bool verify_shards() const;

    /// The files the run's instantiations or macro expansions resolve
    /// something in or skipped a known key of, ascending by path id.
    std::uint32_t instantiation_count() const;

    std::uint32_t instantiation_path(std::uint32_t i) const;

    /// What the run resolved in section `i`'s file, borrowing the TU index;
    /// empty when it only skipped keys there.
    llvm::StringRef instantiation_blob(std::uint32_t i) const;

    /// The known keys of section `i`'s file the run skipped, ascending.
    llvm::ArrayRef<std::uint64_t> skipped_instantiations(std::uint32_t i) const;

    /// A reader over section `i`'s blob, wrapped on first use and cached
    /// like section_shard; an empty shard when the blob is empty or fails
    /// verification.
    const InstantiationShard& instantiation_shard(std::uint32_t i) const;

    /// The instantiation section of `path_id`, or nullopt.
    std::optional<std::uint32_t> instantiation_section_of(std::uint32_t path_id) const;

    /// Visit every symbol of the table that instantiation sections name, in
    /// ascending hash order, with those sections' path ids. Return false
    /// to stop.
    void for_each_instantiation_file(
        llvm::function_ref<bool(SymbolHash, llvm::ArrayRef<std::uint32_t> files)> callback) const;

    /// Visit every symbol of the table in ascending hash order: hash,
    /// identity, and its reference files as path ids. The table leaves out
    /// the file-local symbols no other file names (see find_symbol) and the
    /// external symbols only sections left empty name
    /// (TUIndexOptions::known_variants). Return false from the callback to
    /// stop.
    void for_each_symbol(
        llvm::function_ref<bool(SymbolHash,
                                const SymbolView&,
                                llvm::ArrayRef<std::uint32_t> reference_files)> callback) const;

    /// Look up one symbol by hash: in the table, else among the
    /// sections' own symbols, which name the file-local ones (a
    /// function's locals, a template's parameters).
    std::optional<SymbolView> find_symbol(SymbolHash hash) const;

    /// The sections that may hold entries of `hash`, ascending: its
    /// reference files' for a symbol of the table, else the section
    /// declaring the file-local symbol.
    llvm::SmallVector<std::uint32_t, 4> sections_naming(SymbolHash hash) const;

    /// The paths `hash`'s entries may lie in, `instantiated` for its
    /// instantiation sections: its reference files', or instantiation
    /// files', for a symbol of the table — among them the files a
    /// precompiled header or a module declares a local symbol in, which
    /// hold no section of the TU's — else the file whose section declares
    /// the file-local one.
    llvm::SmallVector<std::uint32_t, 4> paths_naming(SymbolHash hash, bool instantiated) const;

    /// The instantiation sections that may name `hash`, ascending: its
    /// instantiation files' for an external symbol of the table, its
    /// reference files' for another, else the file-local symbol's own.
    llvm::SmallVector<std::uint32_t, 4> instantiation_sections_naming(SymbolHash hash) const;

private:
    /// The section holding `path_id`'s entries, or nullopt when the file had
    /// none (no entries means no contribution). Sections ascend by path id.
    std::optional<std::uint32_t> section_of(std::uint32_t path_id) const;

    /// The path id of the section whose own symbols hold `hash`, for a
    /// symbol the table leaves out.
    std::optional<std::uint32_t> local_path(SymbolHash hash) const;

private:
    /// The verified TU index bytes (owned iff `owned` is set); accessors
    /// read the blob in place from them.
    std::unique_ptr<llvm::MemoryBuffer> owned;

    llvm::StringRef data;

    /// Lazily wrapped per-section readers; the TU index is immutable for
    /// the reader's lifetime, so the cache never invalidates.
    mutable std::vector<Shard> shards;

    mutable std::vector<InstantiationShard> instantiation_shards;

    /// The sections' own symbols with their section's path id, ascending
    /// by hash, the first section first; built on the first lookup past
    /// the table.
    mutable std::optional<std::vector<std::pair<SymbolHash, std::uint32_t>>> local_paths;
};

}  // namespace clice::index
