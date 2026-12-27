module clice:vfs.file_table;

import :support.prelude;
import :vfs.dir_cache;
import :vfs.disk_state;
import :vfs.file_system;
import :vfs.ids;
import :vfs.path;

namespace clice {

/// One compile input paired with the hash of the bytes the compiler actually
/// consumed for it — taken from the compiler's own in-memory buffers at build
/// time, never from a later disk read. A later disk read could describe
/// content the build never saw (the file may change while the build runs),
/// which would poison every staleness check built on it.
///
/// hash == 0 means the consumed bytes were not available for hashing; the
/// staleness check treats such an entry conservatively (rebuild once).
struct ReportedInput {
    std::string path;
    std::uint64_t hash = 0;

    /// Non-empty when the compile reached `path` through a physical
    /// symlink/alias spelling (`accessed != path`).
    std::string accessed;

    /// A place a failed lookup looked: the build saw no file there.
    bool absent = false;
};

/// One dependency of a build's product.
///
/// `version` names the FileVersion the build actually consumed (interned
/// from the worker-reported content hash); its check is paid once per
/// turn for every product and TU referencing it (FileTable::
/// check_version). An invalid version means the build saw no nameable
/// bytes: `absent` distinguishes "the file was absent" — a place a failed
/// lookup looked, or a file gone by the capture — (appearing is the
/// change) from "the bytes could not be hashed" (stale until a rebuild's
/// capture converges). When `alias` is valid, the build reached `file`
/// through that physical symlink/alias path and freshness requires it to
/// still resolve to `file`.
struct Input {
    Fid file;
    VersionID version;
    SpellingID alias;
    bool absent = false;

    friend bool operator==(const Input&, const Input&) = default;
};

/// Staleness snapshot for build products (PCH, PCM, AST, synthesized
/// header preambles): the consumed versions, checked via inputs_hold.
using Inputs = llvm::SmallVector<Input>;

/// The master-side table of every file the workspace touches: a path is
/// interned once to a compact fid, and downstream code references files
/// by fid. A fid names a file's identity (CanonicalPath): symlinked and,
/// on Windows, case-variant, junction and subst spellings of one file
/// share it, while hardlinks stay distinct fids.
///
/// Paths are UTF-8. A POSIX name that is not survives interning, but no
/// client can name it (LSP and the query protocol carry UTF-8 text), and
/// a compilation database entry holding one is skipped: such names are a
/// known limitation.
struct FileTable {
    llvm::BumpPtrAllocator allocator;
    llvm::SmallVector<llvm::StringRef> spellings;
    llvm::StringMap<Fid> canonical_ids;
    llvm::SmallVector<llvm::StringRef> aliases;
    llvm::StringMap<SpellingID> alias_ids;
    llvm::DenseMap<SpellingID, Fid> alias_targets;

    /// The file a path names and the spelling it was reached by: canonical
    /// paths encode `Fid` directly with zero alias-table entries; symlink and
    /// unnormalized spellings receive a compact alias `SpellingID`.
    std::pair<Fid, SpellingID> intern_spelling(const Spelling& path);

    /// Like intern_spelling(), but re-resolves an already-known alias against
    /// disk (used on compilation database reload so retargeted source symlinks
    /// rebind). Canonical paths still hit the table with zero syscalls.
    std::pair<Fid, SpellingID> rebind_spelling(const Spelling& path);

    /// The file a path names: every spelling of it — through symlinks,
    /// `.`/`..` segments, and on Windows case variants, junctions and
    /// subst drives — interns to the fid of its identity, which is also
    /// what resolve() gives back.
    Fid intern(const Spelling& path);

    /// Intern a non-canonical spelling into the alias table without probing
    /// the disk (used when reloading persisted alias dependencies).
    SpellingID intern_alias(const Spelling& path);

    /// Intern a persisted canonical path directly by identity without
    /// re-resolving it through today's symlinks.
    Fid intern_identity(const Spelling& canonical_path);

    /// An identity names its own file.
    Fid intern(CanonicalRef identity);

    CanonicalRef resolve(Fid fid) const {
        assert(fid.raw < spellings.size());
        return CanonicalRef(spellings[fid.raw]);
    }

    /// Look up a path without interning it.
    std::optional<Fid> find(const Spelling& path) const;

    /// Look up the SpellingID of a path already interned in the table without
    /// touching disk; invalid when unseen.
    SpellingID find_spelling(const Spelling& path) const;

    /// The path named by `id`.
    Spelling spelling(SpellingID id) const;

    /// A default file-level spelling for `fid` (for file-level rules and UI
    /// when no compilation context spelling is in hand): an alias seen for
    /// `fid` while it still resolves to `fid`, else its canonical identity.
    Spelling spelling(Fid fid) const;

    /// The `SpellingID` form of `spelling(Fid)`.
    SpellingID default_spelling(Fid fid) const;

    /// The path a user knows a file by: the one its open document was
    /// opened under, else a path in a workspace folder — its identity under
    /// the folder it lies in, or the path the build reaches it by when only
    /// that lies in one (a link in the folder to shared sources outside) —
    /// else its identity. Everything the user is shown — URIs, query
    /// output — names files this way.
    std::string display(Fid fid) const;

    /// display() of the file a worker or an index names by its identity,
    /// interned first, so that an open document shows under its own name.
    std::string display_identity(llvm::StringRef identity);

    /// A path by its identity, under the path the workspace folder it lies
    /// in shows under (a folder opened through a symlink) or as it is
    /// outside every folder.
    std::string display(CanonicalRef identity) const;

    /// An open document names its file this way until it closes: as the
    /// client writes it, on Windows the drive letter in the client's case,
    /// which display() gives back for the URIs the client is sent.
    void show_as(Fid fid, llvm::StringRef path) {
        shown[fid] = path.str();
    }

    /// The path the file's open document was opened under, if one is.
    std::optional<llvm::StringRef> shown_as(Fid fid) const {
        auto it = shown.find(fid);
        return it != shown.end() ? std::optional<llvm::StringRef>(it->second) : std::nullopt;
    }

    void unshow(Fid fid) {
        shown.erase(fid);
    }

    /// Files under the workspace folder the client writes as `root` show
    /// under that path, its `..` segments folded away while the folded path
    /// still names the same directory: the URIs the client is sent keep the
    /// drive letter's case it wrote.
    void spell_root(llvm::StringRef root);

    /// Stop showing files under a root spell_root recorded.
    void unspell_root(llvm::StringRef root);

    llvm::DenseMap<Fid, std::string> shown;

    /// Default alias for file-level rules and display when a file was reached
    /// through a symlink; compilation paths carry their own SpellingID.
    llvm::DenseMap<Fid, SpellingID> default_alias;

    /// A workspace folder spell_root recorded: its identity, the spelling
    /// it was opened under, `..` folded, and the one files under it show
    /// under — the opened one while it names the folder — with the drive
    /// letter of `written`: then the root spell_root was given.
    struct Folder {
        CanonicalPath identity;
        Spelling opened;
        Spelling shown;
        std::string written;
    };

    llvm::SmallVector<Folder> folders;

    /// What the disk held at each file's last look, and the changes those
    /// looks saw.
    vfs::DiskState disk{
        spellings,
        aliases,
        [this](SpellingID alias) { return resolve_alias(alias); },
        [this](SpellingID alias) { clear_alias(alias); },
    };

    /// A content version of a file: `content_hash` names the bytes (for
    /// build products, the bytes the build consumed — reported by the
    /// worker, never replaced by a later disk read). Whether the disk still
    /// holds them is asked of the file's own observation, never recorded
    /// on the version.
    struct FileVersion {
        Fid fid;
        std::uint64_t content_hash = 0;
    };

    /// Version table, indexed by VersionID. The table is append-only:
    /// persistence garbage-collects unreferenced versions from the blob it
    /// writes, never from memory, so a version one consumer stops
    /// referencing can still anchor another consumer's staleness check.
    /// Persisted indexes name versions by ids of their own
    /// (index::ProjectIndex maps them), so these ids live one session.
    llvm::SmallVector<FileVersion> versions;
    llvm::DenseMap<std::pair<Fid, std::uint64_t>, VersionID> version_ids;

    const FileVersion& version(VersionID vid) const {
        assert(vid.raw < versions.size());
        return versions[vid.raw];
    }

    /// The version id for (fid, content hash), interning a new record on
    /// first sight.
    VersionID intern_version(Fid fid, std::uint64_t content_hash);

    /// Directory listings kept across operations.
    vfs::DirCache dirs;

    /// Whether the disk still holds a version's bytes, looked at once per
    /// turn.
    vfs::DiskState::CheckResult check_version(VersionID vid);

    /// Whether a physical alias still resolves to `expected`, returning the
    /// currently observed canonical target (invalid if missing).
    Fid check_alias(SpellingID alias, Fid expected);

private:
    Fid resolve_alias(SpellingID alias);

    void clear_alias(SpellingID alias);
};

/// The file `fid` as rules see it (file-level default spelling).
RulePath rule_path(const FileTable& files, Fid fid);

/// The file `fid` as rules see it under a specific compilation spelling.
RulePath rule_path(const FileTable& files, Fid fid, SpellingID spelling);

/// Whether every consumed version still matches the disk, any text of
/// `any_text` aside (not its absence); see FileTable::check_version and Input
/// for the per-reference absent policy. Every dependency is looked at, so the
/// changes one check finds cascade together.
bool inputs_hold(FileTable& files, const Inputs& snap, Fid any_text = {});

/// Capture a staleness snapshot from a build's reported inputs, interning
/// the consumed versions into the shared table.
///
/// `deps` carries the consumed-content hashes the worker computed at build
/// time; `started_at` is milliseconds since epoch, sampled before the build
/// started. A dependency the worker could not hash takes its hash from
/// the disk only when the file is untouched since `started_at`.
Inputs intern_inputs(FileTable& files, llvm::ArrayRef<ReportedInput> deps, std::int64_t started_at);

/// The file as the disk holds it now, as a dependency of a build that
/// reported nothing it read: a crash. None when the file cannot be read.
std::optional<Input> current_input(FileTable& files, Fid file);

/// Append the entries of `parts` that `into` lacks. A module's snapshot
/// already carries its imports', so a plain concatenation of several
/// repeats a module's inputs once per import path to it — exponentially
/// many over a deep partition graph.
void merge_inputs(Inputs& into, llvm::ArrayRef<const Inputs*> parts);

}  // namespace clice
