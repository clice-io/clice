module clice:vfs.path;

import :support.prelude;

namespace clice {
namespace path {

using namespace fs::path;

/// `base` with each of `parts` pushed onto it in turn: a part that is
/// absolute takes the place of the path before it.
template <typename... Parts>
std::string join(llvm::StringRef base, const Parts&... parts) {
    std::string joined(base);
    path::push(joined, llvm::StringRef(parts)...);
    return joined;
}

/// Windows accepts either separator and either drive case, so every path
/// clice keeps is spelled one way, with forward slashes and the drive in
/// lower case; only the documents and folders the client names keep its
/// own case (FileTable::show_as, FileTable::spell_root). On POSIX a path
/// is its raw bytes — '\' and "C:" are ordinary filename characters — and
/// canonicalization must not touch it.
inline void canonicalize(kotatsu::buffer_ref p) {
    path::to_slash(p);
    path::lowercase_drive(p);
}

/// `path` with the drive letter of `written`, a path on the same drive, in
/// the case `written` has it: canonicalization lowers it.
inline std::string with_drive_of(std::string path, llvm::StringRef written) {
    if(path::root(written).prefix == path::Prefix::Drive) {
        path[0] = written[0];
    }
    return path;
}

}  // namespace path

struct FileTable;
struct RulePath;
class CanonicalRef;
class CanonicalPath;

/// A path the way an input wrote it, joined onto the directory the input's
/// relative paths are relative to: absolute, canonically spelled, without
/// `.` segments or a trailing separator. `..` stays: the OS resolves it
/// past symlinks, so only the identity (CanonicalPath) interprets it. Kept
/// where a lookup depends on how a path was written — the directory a
/// quoted include starts from, the file a rendered command names. Two
/// spellings compare as text; only identities (CanonicalPath) tell whether
/// they name one file.
class Spelling {
public:
    /// None: no path.
    Spelling() = default;

    /// `text` as an input wrote it, relative to `base`; absolute text
    /// stands alone.
    Spelling(llvm::StringRef text, const Spelling& base);

    /// A path already absolute: clang's file names, the worker protocol,
    /// persisted paths.
    static Spelling absolute(llvm::StringRef text);

    /// The directory command-line arguments are relative to.
    static Spelling cwd();

    /// An identity spells itself.
    explicit Spelling(CanonicalRef identity);

    operator llvm::StringRef() const {
        return text;
    }

    operator std::string_view() const {
        return text;
    }

    /// For LLVM's file APIs; points into this object, so it lives for the
    /// call it is passed to.
    operator llvm::Twine() const {
        return llvm::Twine(text);
    }

    const std::string& str() const& {
        return text;
    }

    std::string str() && {
        return std::move(text);
    }

    bool empty() const {
        return text.empty();
    }

    /// The directory holding it, as spelled.
    Spelling parent() const;

    /// The path with its `..` segments resolved as text, as if no
    /// directory they climb out of were a symlink.
    Spelling folded() const;

    /// Like folded(), but keeps `..` whenever folding would move the parent
    /// directory across a symlink.
    Spelling folded_safe() const;

    friend auto operator<=>(const Spelling&, const Spelling&) = default;

private:
    std::string text;
};

/// A path naming a file or directory by its identity, the way the file
/// table and the worker do: the name the OS gives its longest existing
/// prefix, the rest appended as spelled with `.`/`..` removed, canonically
/// spelled. The OS's name follows symlinks everywhere; on Windows it also
/// carries the on-disk case and follows junctions and subst drives, which
/// is exactly what clang merges into one file there. Two spellings of one
/// file compare equal whether it exists yet or not.
///
/// Only resolution (CanonicalPath's constructor), the file table, the name
/// a compile gives a file it read (RulePath::input) and the derivations
/// below (parent(), and entry() on its caller's word) make one, and one
/// never compares with a plain string: a spelling taken for an identity is
/// a compile error. Either reads as a plain string wherever a spelling will
/// do.
class CanonicalRef {
public:
    CanonicalRef() = default;

    operator llvm::StringRef() const {
        return text;
    }

    operator std::string_view() const {
        return text;
    }

    /// For LLVM's file APIs; points into this object, so it lives for the
    /// call it is passed to.
    operator llvm::Twine() const {
        return llvm::Twine(text);
    }

    explicit operator std::string() const {
        return text.str();
    }

    std::string str() const {
        return text.str();
    }

    /// Null-terminated.
    const char* data() const {
        return text.data();
    }

    std::size_t size() const {
        return text.size();
    }

    bool empty() const {
        return text.empty();
    }

    /// The directory holding it, itself an identity.
    CanonicalPath parent() const;

    /// A path a directory walk from here reached without following a
    /// symlink, itself an identity: every component below this one is a
    /// real directory entry.
    CanonicalPath entry(llvm::StringRef path) const;

private:
    friend class CanonicalPath;
    friend struct FileTable;
    friend struct RulePath;

    explicit CanonicalRef(llvm::StringRef text) : text(text) {}

    llvm::StringRef text;
};

class CanonicalPath {
public:
    CanonicalPath() = default;

    /// The identity of what `spelled` names.
    explicit CanonicalPath(const Spelling& spelled);

    CanonicalPath(CanonicalRef ref) : text(ref.str()) {}

    operator CanonicalRef() const {
        return CanonicalRef(text);
    }

    operator llvm::StringRef() const {
        return text;
    }

    operator std::string_view() const {
        return text;
    }

    /// For LLVM's file APIs; points into this object, so it lives for the
    /// call it is passed to.
    operator llvm::Twine() const {
        return llvm::Twine(text);
    }

    const std::string& str() const& {
        return text;
    }

    std::string str() && {
        return std::move(text);
    }

    std::size_t size() const {
        return text.size();
    }

    bool empty() const {
        return text.empty();
    }

private:
    friend class CanonicalRef;

    struct Resolved {};

    CanonicalPath(Resolved, llvm::StringRef text) : text(text) {}

    std::string text;
};

/// An identity: a CanonicalRef, a CanonicalPath, or a type wrapping one
/// by inheritance (a reflected configuration field).
template <typename T>
concept Canonical = std::same_as<T, CanonicalRef> || std::derived_from<T, CanonicalPath>;

template <Canonical L, Canonical R>
bool operator==(const L& lhs, const R& rhs) {
    return llvm::StringRef(lhs) == llvm::StringRef(rhs);
}

template <Canonical L, Canonical R>
std::strong_ordering operator<=>(const L& lhs, const R& rhs) {
    return llvm::StringRef(lhs).compare(llvm::StringRef(rhs)) <=> 0;
}

/// An identity compares with an identity only.
template <typename L, typename R>
    requires (Canonical<L> != Canonical<R>)
bool operator==(const L& lhs, const R& rhs) = delete;

template <typename L, typename R>
    requires (Canonical<L> != Canonical<R>)
std::strong_ordering operator<=>(const L& lhs, const R& rhs) = delete;

/// A file as rules see it: its identity, symlinks resolved, and the path the
/// build reaches it by (FileTable::spelling), through the links its identity
/// resolves. A pattern matching either of its names matches the file.
struct RulePath {
    /// A file known by its identity alone, as a walk names it.
    RulePath(CanonicalRef identity) : identity(identity), spelled(identity.str()) {}

    RulePath(const CanonicalPath& identity) : RulePath(CanonicalRef(identity)) {}

    /// `spelled` with its `..` folded by text: a path climbing out of a
    /// directory (Meson's `build/../src/a.c`) names no file in it.
    RulePath(CanonicalRef identity, const Spelling& spelled) :
        identity(identity), spelled(spelled.folded().str()) {}

    /// A file a compile read, by the identity the compile names it by
    /// (CompilationUnit::file_path) and the path clang reached it by.
    static RulePath input(llvm::StringRef identity, const Spelling& reached);

    /// What a pattern is matched against: the identity, then the spelled
    /// path where it differs.
    llvm::SmallVector<llvm::StringRef, 2> names() const;

    CanonicalRef identity;
    std::string spelled;
};

namespace path {

/// How far `other` sits from `path` in the directory tree: how much of
/// `path` lies past the directories the two share, then how many
/// directories deeper `other` goes below them.
std::pair<std::size_t, std::size_t> tree_distance(llvm::StringRef path, llvm::StringRef other);

/// How many directory names the directories of the two files end in alike,
/// from the innermost out: `include/clang/Sema/Sema.h` and
/// `lib/Sema/SemaExpr.cpp` share one, as the sources of a part of a project
/// mirror the directories of its headers.
std::size_t shared_trailing_directories(llvm::StringRef path, llvm::StringRef other);

/// How configuration and persisted names spell the project root.
constexpr inline llvm::StringRef workspace_anchor = "${workspace}";

/// The name records that outlive the checkout's location give a path:
/// `${workspace}/rel` under the project root, so the index database and
/// the hashes of symbols and commands survive a move of the checkout; any
/// other path, and every path without a project root, stays as it is. Points
/// into `p` or `storage`.
llvm::StringRef portable(llvm::StringRef p,
                         llvm::StringRef project_root,
                         llvm::SmallVectorImpl<char>& storage);

/// The path a portable name names in the checkout at `project_root`.
/// Points into `name` or `storage`.
llvm::StringRef local(llvm::StringRef name,
                      llvm::StringRef project_root,
                      llvm::SmallVectorImpl<char>& storage);

using fs::path::is_within;

/// Whether the identity `p` is `ancestor` or lies under it.
template <Canonical P, Canonical A>
bool is_within(const P& p, const A& ancestor) {
    return is_within(llvm::StringRef(p), llvm::StringRef(ancestor));
}

/// An identity lies under an identity only.
template <typename P, typename A>
    requires (Canonical<P> != Canonical<A>)
bool is_within(const P& p, const A& ancestor) = delete;

}  // namespace path

inline CanonicalPath CanonicalRef::parent() const {
    return CanonicalPath(CanonicalPath::Resolved{}, path::parent(text));
}

inline CanonicalPath CanonicalRef::entry(llvm::StringRef path) const {
    assert(path::is_within(path, text));
    return CanonicalPath(CanonicalPath::Resolved{}, path);
}

namespace path {

/// Visit the identity `start` and its ancestors, nearest first, until
/// `visit` returns false.
inline void walk_ancestors(CanonicalRef start, llvm::function_ref<bool(CanonicalRef)> visit) {
    for(CanonicalPath dir = start; visit(dir);) {
        auto parent = CanonicalRef(dir).parent();
        if(parent.empty()) {
            return;
        }
        dir = std::move(parent);
    }
}

}  // namespace path

}  // namespace clice

/// Not every Canonical type: an annotated field formats through kotatsu's
/// annotation formatter, which defers to this one.
template <typename T>
    requires std::same_as<T, clice::CanonicalRef> || std::same_as<T, clice::CanonicalPath>
struct std::formatter<T> : std::formatter<llvm::StringRef> {
    template <typename FormatContext>
    auto format(const T& value, FormatContext& ctx) const {
        return std::formatter<llvm::StringRef>::format(llvm::StringRef(value), ctx);
    }
};

template <>
struct std::formatter<clice::Spelling> : std::formatter<llvm::StringRef> {
    template <typename FormatContext>
    auto format(const clice::Spelling& value, FormatContext& ctx) const {
        return std::formatter<llvm::StringRef>::format(llvm::StringRef(value), ctx);
    }
};
