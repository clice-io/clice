module clice:vfs.ids;

import :support.prelude;

namespace clice {

/// A file id: the FileTable's compact handle for one interned path
/// spelling. A distinct type so fids, version ids and other integers
/// cannot mix silently. Default-constructed = invalid ("no file").
struct Fid {
    std::uint32_t raw = ~0u;

    constexpr bool valid() const {
        return raw != ~0u;
    }

    friend constexpr auto operator<=>(Fid, Fid) = default;
};

/// A version id: the FileTable's handle for one (file, content hash)
/// pair. Default-constructed = invalid ("no version").
struct VersionID {
    std::uint32_t raw = ~0u;

    constexpr bool valid() const {
        return raw != ~0u;
    }

    friend constexpr auto operator<=>(VersionID, VersionID) = default;
};

/// A spelling id: the FileTable's compact handle for how a path is spelled.
/// High bit 0 encodes a canonical path directly (`raw == fid.raw`), taking
/// zero table entries for canonical paths; high bit 1 indexes
/// `FileTable::aliases`. Default-constructed = invalid ("no spelling").
struct SpellingID {
    constexpr static std::uint32_t alias_bit = 1u << 31;

    std::uint32_t raw = ~0u;

    constexpr bool valid() const {
        return raw != ~0u;
    }

    constexpr bool is_alias() const {
        return valid() && (raw & alias_bit) != 0;
    }

    constexpr Fid canonical_fid() const {
        assert(valid() && !is_alias());
        return Fid{raw};
    }

    constexpr std::uint32_t alias_index() const {
        assert(is_alias());
        return raw & ~alias_bit;
    }

    constexpr static SpellingID canonical(Fid fid) {
        assert(fid.valid() && (fid.raw & alias_bit) == 0);
        return SpellingID{fid.raw};
    }

    constexpr static SpellingID alias(std::uint32_t index) {
        assert((index & alias_bit) == 0 && index != ~alias_bit);
        return SpellingID{alias_bit | index};
    }

    friend constexpr auto operator<=>(SpellingID, SpellingID) = default;
};

}  // namespace clice

template <>
struct llvm::DenseMapInfo<clice::Fid> {
    static unsigned getHashValue(clice::Fid fid) {
        return DenseMapInfo<std::uint32_t>::getHashValue(fid.raw);
    }

    static bool isEqual(clice::Fid lhs, clice::Fid rhs) {
        return lhs == rhs;
    }
};

template <>
struct llvm::DenseMapInfo<clice::VersionID> {
    static unsigned getHashValue(clice::VersionID vid) {
        return DenseMapInfo<std::uint32_t>::getHashValue(vid.raw);
    }

    static bool isEqual(clice::VersionID lhs, clice::VersionID rhs) {
        return lhs == rhs;
    }
};

template <>
struct llvm::DenseMapInfo<clice::SpellingID> {
    static unsigned getHashValue(clice::SpellingID id) {
        return DenseMapInfo<std::uint32_t>::getHashValue(id.raw);
    }

    static bool isEqual(clice::SpellingID lhs, clice::SpellingID rhs) {
        return lhs == rhs;
    }
};

/// Ids appear directly in log messages and test-failure output; format
/// as the raw id.
template <>
struct std::formatter<clice::Fid> : std::formatter<std::uint32_t> {
    auto format(clice::Fid fid, auto& ctx) const {
        return std::formatter<std::uint32_t>::format(fid.raw, ctx);
    }
};

template <>
struct std::formatter<clice::VersionID> : std::formatter<std::uint32_t> {
    auto format(clice::VersionID vid, auto& ctx) const {
        return std::formatter<std::uint32_t>::format(vid.raw, ctx);
    }
};

template <>
struct std::formatter<clice::SpellingID> : std::formatter<std::uint32_t> {
    auto format(clice::SpellingID id, auto& ctx) const {
        return std::formatter<std::uint32_t>::format(id.raw, ctx);
    }
};
