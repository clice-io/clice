module clice:vfs.file_system;

import :support.prelude;

namespace clice {

namespace vfs {

/// What a status says about a file's bytes: two equal stamps of one path
/// describe the same bytes, as far as a status can tell. The change time
/// is what makes that hold for a file replaced under its name with its
/// size and mtime kept (`cp -p`, `rsync -a`): nothing sets it back.
struct Stamp {
    std::uint64_t size = 0;
    std::int64_t mtime_ns = 0;
    std::int64_t ctime_ns = 0;
    fs::FileID id;

    static Stamp of(const fs::Status& status) {
        return {
            .size = status.size,
            .mtime_ns = status.mtime.time_since_epoch().count(),
            .ctime_ns = status.ctime.time_since_epoch().count(),
            .id = status.id,
        };
    }

    friend bool operator==(const Stamp&, const Stamp&) = default;
};

/// Filesystem mtime-granularity guard for freshness baselines: a stat fast
/// path is only recorded for a file whose mtime precedes the reference
/// moment by at least this much. Closer to it, a coarse-granularity
/// filesystem (FAT stores 2s mtimes, several network filesystems whole
/// seconds) could stamp a write the reference never saw with a timestamp
/// from before it — so those files re-earn their fast path through one
/// hash comparison instead.
constexpr inline std::int64_t mtime_guard_ns = 2'000'000'000;

/// The newest mtime (ns) a file may carry and still be provably untouched
/// since the reference moment `at_ms` (a build start, or "now" for
/// content read on the spot).
constexpr std::int64_t stat_baseline_before_ns(std::int64_t at_ms) {
    return at_ms * 1'000'000 - mtime_guard_ns;
}

/// Whether a stat taken now carrying `mtime_ns` may guarantee what it
/// describes beyond this moment.
bool stable_mtime(std::int64_t mtime_ns);

/// A status as clang's file system interface reports it, under `name`.
llvm::vfs::Status to_llvm(const fs::Status& status, llvm::StringRef name);

}  // namespace vfs

/// One observation of a file's on-disk bytes: the hash of the bytes a
/// single read returned (vfs::content_hash), and the stamp describing them.
/// Captured under the pairing discipline (see vfs::read_observed) so the
/// two halves are same-source: `paired` says the pre/post fstats of the
/// read agreed, `reliable` additionally says the mtime lay outside the
/// filesystem mtime-granularity guard window — only then may the stamp
/// serve as a fast-path baseline for skipping future reads. An unpaired or
/// unreliable observation still carries a true hash of the bytes read.
struct DiskObservation {
    vfs::Stamp stamp;
    std::uint64_t hash = 0;
    bool paired = false;
    bool reliable = false;
    bool utf8 = true;
};

/// A completed observed read: the observation plus the text of the bytes it
/// hashed (see vfs::without_bom).
struct ObservedFile {
    DiskObservation obs;
    std::string text;
};

namespace vfs {

constexpr llvm::StringLiteral byte_order_mark = "\xEF\xBB\xBF";

/// A source file's text as every part of clice sees it: its bytes without
/// a leading UTF-8 byte order mark — the text an editor shows and sends.
/// Clang reads the bytes, counting the mark in its offsets (see
/// CompilationUnit::decompose).
inline llvm::StringRef without_bom(llvm::StringRef bytes) {
    llvm::StringRef text = bytes;
    text.consume_front(byte_order_mark);
    return text;
}

/// How far an offset into `bytes` runs ahead of the same place in their
/// text (see without_bom).
inline std::uint32_t bom_length(llvm::StringRef bytes) {
    return bytes.starts_with(byte_order_mark) ? byte_order_mark.size() : 0;
}

/// The hash of a file's `bytes`, which every staleness check compares and
/// the file table's versions name: their xxh3, a byte order mark included,
/// since what clang builds from them depends on it.
inline std::uint64_t content_hash(llvm::StringRef bytes) {
    return llvm::xxh3_64bits(bytes);
}

/// A file operation that failed, on the path it was given: formatted, the
/// sentence a message about it needs, "cannot read <path>: <reason>".
struct FileError {
    enum class Operation : std::uint8_t {
        Read,
        List,
        Write,
        CreateDirectory,
        Remove,
    };

    Operation operation = Operation::Read;

    std::string path;

    std::error_code code;
};

/// A file's bytes, a byte order mark kept. Read, never mapped: Windows
/// refuses an editor's save over a mapped file.
std::expected<std::string, FileError> read_bytes(llvm::StringRef path);

/// A file's text (see without_bom), read as read_bytes reads it.
std::expected<std::string, FileError> read_text(llvm::StringRef path);

/// The names in a directory.
std::expected<std::vector<std::string>, FileError> list_names(llvm::StringRef directory);

std::expected<void, FileError> write_file(llvm::StringRef path, llvm::StringRef content);

/// A directory and each missing one above it.
std::expected<void, FileError> create_directories(llvm::StringRef path);

/// A file, a symlink or an empty directory; nothing there is no error.
std::expected<void, FileError> remove(llvm::StringRef path);

/// Whether the file at `path` starts with a UTF-8 byte order mark, which
/// its text leaves out (see without_bom); none when it cannot be read.
std::optional<bool> starts_with_bom(llvm::StringRef path);

/// Writes `text` as the whole of the file at `path`, after a UTF-8 byte
/// order mark when `bom`: a file read as text, rewritten, keeps the mark
/// it had.
std::expected<void, FileError> write_text(llvm::StringRef path, llvm::StringRef text, bool bom);

/// A file read under the pairing discipline, its bytes hashed and its text
/// kept: open a handle, fstat it, read through it, fstat again. Equal
/// fstats prove the stat describes the bytes (an in-place write racing the
/// read moves the mtime between the two fstats; a rename-over does not
/// affect the open handle at all). A post-fstat mtime inside the guard
/// window (coarse-granularity filesystems) demotes the pair to unreliable:
/// a racing write can arrive within one mtime tick, so such a stat must
/// not suppress future reads. Safe to call from any thread. `padding` bytes
/// of room stay past the text, which a parser reading in wide blocks needs.
std::expected<ObservedFile, FileError> read_observed(llvm::StringRef path, std::size_t padding = 0);

/// The file statuses of one operation (a dependency check, a compile). On
/// Windows a directory asked about often enough within the operation is
/// listed once, and its entries answer the rest: one listing costs about
/// what a few statuses by name do. A name the listing lacks, a link, a
/// remote or oversized directory, a directory seen to hold hard links and
/// one whose listing disagrees with a status by name of the first file it
/// answers take fs::status. Elsewhere every status is fs::status.
class StatusBatch {
public:
    std::expected<fs::Status, std::error_code> status(llvm::StringRef path);

#ifdef _WIN32

private:
    struct Directory {
        unsigned asked = 0;
        bool listed = false;
        /// Whether an answer of the listing was checked against a status by
        /// name.
        bool checked = false;
        /// Empty when the directory could not be listed, or its listing
        /// disagreed with a status by name.
        llvm::StringMap<fs::Status> entries;
    };

    llvm::StringMap<Directory> directories;
#endif
};

/// Warns of a directory fs::walk could not read, unless it is missing.
void warn_unreadable(const fs::Walk::Error& error);

/// Map a PCH from clice's store for the process's compiles: while the
/// mapping returned lives, every compile opening the file reads it, where
/// Windows would page a fresh mapping in fault by fault, on every compile.
/// The store gives each PCH build a name of its own and never rewrites one,
/// so a kept mapping stays the file's bytes. Nothing else qualifies — a PCM
/// is rebuilt under the name it had — since on Windows a held mapping stops
/// anyone from replacing the file. Null when the file does not map.
std::shared_ptr<const llvm::MemoryBuffer> keep_mapped(llvm::StringRef path);

/// The files on disk that the compiles of one command do not see, by the
/// search directory holding them.
struct HiddenFiles {
    struct Dir {
        /// A Spelling.
        std::string path;

        /// Relative to `path`, `/`-separated, sorted.
        std::vector<std::string> names;
    };

    std::vector<Dir> dirs;

    /// Whether the absolute `path`, however spelled, names one of them.
    bool hides(llvm::StringRef path) const;
};

/// The file system one compile sees: the disk's bytes, as the compiler reads
/// them, less the files its command hides. Clang sets its working
/// directory, so every compile gets its own; an overlay wraps a fresh one.
class View : public llvm::RTTIExtends<View, llvm::vfs::ProxyFileSystem> {
public:
    static char ID;

    explicit View(HiddenFiles hidden = {}) :
        RTTIExtends(llvm::vfs::createPhysicalFileSystem()), hidden(std::move(hidden)) {}

    llvm::ErrorOr<llvm::vfs::Status> status(const llvm::Twine& path) override;

    /// Named by the path the OS opened (its RealName), which names include
    /// results and drives `-Wnonportable-include-path`.
    llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>>
        openFileForRead(const llvm::Twine& path) override;

    llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>>
        openFileForReadBinary(const llvm::Twine& path) override;

    /// Record the consumed content hash of `path` when this view reads it
    /// (used for `-ivfsoverlay` YAML files, which Clang does not keep in the
    /// SourceManager).
    void watch_content(llvm::StringRef path);

    /// Physical alias paths opened through this view whose anchored spelling
    /// differs from the file's canonical path (spelled -> canonical). Empty
    /// when every opened source file was reached canonically.
    const llvm::StringMap<std::string>& opened_aliases() const {
        return aliases;
    }

    /// The content hash recorded for a watch_content() path; nullopt when the
    /// path was never read (absent or unread).
    std::optional<std::uint64_t> watched_hash(llvm::StringRef path) const;

private:
    llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>> open(const llvm::Twine& path, bool source);

private:
    StatusBatch statuses;

    HiddenFiles hidden;

    llvm::StringMap<std::string> aliases;

    std::shared_ptr<llvm::StringMap<std::uint64_t>> watched_hashes;
};

/// Unwrap any OverlayFileSystem layers around `fs` to find the underlying
/// vfs::View; nullptr when the compile runs over an in-memory test VFS.
View* find_view(llvm::vfs::FileSystem* fs);

}  // namespace vfs

}  // namespace clice

template <>
struct std::formatter<clice::vfs::FileError> : std::formatter<std::string> {
    template <typename FormatContext>
    auto format(const clice::vfs::FileError& error, FormatContext& ctx) const {
        using enum clice::vfs::FileError::Operation;
        auto verb = [&] {
            switch(error.operation) {
                case Read: return "read";
                case List: return "list";
                case Write: return "write";
                case CreateDirectory: return "create the directory";
                case Remove: return "remove";
            }
            std::unreachable();
        }();
        return std::formatter<std::string>::format(
            std::format("cannot {} {}: {}", verb, error.path, error.code.message()),
            ctx);
    }
};
